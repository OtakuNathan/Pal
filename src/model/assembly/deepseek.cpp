#include "../../include/pal_native/variant_access.hpp"
#include "../../include/pal_native/drain.hpp"
#include "../../include/pal_native/storage/owner.hpp"
#include "../../include/pal_native/json_write.hpp"
#include <utility>
#include "../../include/pal_native/transfer.hpp"
#include "builtin_binding_policy.hpp"
#include "pal_native/model_assembly.hpp"
#include "api_key_access.hpp"
#include "deepseek/body.hpp"
#include <map>
#define SM_DEF "deepseek_recovery_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::model {
namespace {
using namespace deepseek;
Failure hook_failure(std::string diagnostic, Extent extent = Extent::submitted) {
    return {FailureKind::protocol, extent, transfer::move(diagnostic), {}, nullptr,
            ir::ErrorKind::schema};
}
class ProjectedParts {
    std::vector<ir::Part> values;

  public:
    void append(ir::Part part) {
        if (auto* text = std::get_if<ir::Text>(&part)) {
            if (text->text.empty())
                return;
            if (!values.empty())
                if (auto* previous = std::get_if<ir::Text>(&values.back())) {
                    previous->text += text->text;
                    return;
                }
        }
        if (auto* reason = std::get_if<ir::Reasoning>(&part)) {
            if (reason->text.empty() && !reason->redacted)
                return;
            if (!values.empty())
                if (auto* previous = std::get_if<ir::Reasoning>(&values.back());
                    previous && previous->redacted == reason->redacted) {
                    previous->text += reason->text;
                    return;
                }
        }
        values.push_back(transfer::move(part));
    }
    std::vector<ir::Part> take() {
        return std::exchange(values, {});
    }
};
std::string replay_text(ir::MessageView message) {
    if (!message.replay)
        return {};
    // Provider-private recovery data is read only from its own replay.
    return message.read_replay([](ir::Replay const* replay) -> std::string {
        if (!replay->payload.is_object())
            return {};
        auto field_text = [](ir::Json const* node, char const* field) {
            if (!node->is_object())
                return std::string{};
            auto value = node->find(field);
            return value != node->end() && value->is_string() ? value->get<std::string>()
                                                              : std::string{};
        };
        std::string text;
        if (replay->shape.value == "anthropic_messages") {
            auto content = replay->payload.find("content");
            if (content != replay->payload.end() && content->is_array())
                for (auto block = (*content).cbegin(); block != (*content).cend(); ++block)
                    if (field_text(&*block, "type") == "text")
                        text += field_text(&*block, "text");
        } else if (replay->shape.value == "openai_completion") {
            auto raw = replay->payload.find("message");
            if (raw != replay->payload.end())
                text.assign(field_text(&*raw, "content"));
        } else if (replay->shape.value == "openai_response") {
            auto output = replay->payload.find("output");
            if (output != replay->payload.end() && output->is_array())
                for (auto item = (*output).cbegin(); item != (*output).cend(); ++item)
                    if (field_text(&*item, "type") == "message") {
                        auto content = item->find("content");
                        if (content != item->end() && content->is_array())
                            for (auto block = (*content).cbegin(); block != (*content).cend();
                                 ++block) {
                                auto kind = field_text(&*block, "type");
                                if (kind == "output_text")
                                    text += field_text(&*block, "text");
                                else if (kind == "refusal")
                                    text += field_text(&*block, "refusal");
                            }
                    }
        }
        return text;
    });
}
ir::Result<std::string> recovery_prefix(ir::RequestRef request) {
    if (!request || !request->messages)
        return grammar_error("DeepSeek missing request");
    if (!request->messages->empty() &&
        request->messages->back().semantic_kind != "output_continuation")
        return std::string{};
    std::vector<ir::MessageRange> active;
    // Never scan frozen L. A recovery continuation is part of current R.
    if (request->frozen_input)
        for (auto slice : request->frozen_input->slices())
            active.push_back(slice.messages());
    if (request->active_input)
        for (auto slice : request->active_input->slices())
            active.push_back(slice.messages());
    active.emplace_back(request->messages);
    bool checked = false, stop = false;
    std::vector<std::string> fragments;
    for (auto it = active.rbegin(); it != active.rend() && !stop; ++it) {
        for (auto n = it->size(); n > 0; --n) {
            auto message = (*it)[static_cast<std::ptrdiff_t>(n - 1)];
            if (!checked) {
                checked = true;
                if (message.semantic_kind != "output_continuation")
                    return std::string{};
            }
            if (message.role == ir::Role::user && message.semantic_kind == "output_continuation")
                continue;
            if (message.role == ir::Role::assistant &&
                message.recovery_replay() == ir::RecoveryReplay::preserve) {
                auto text = replay_text(message);
                if (text.empty())
                    return grammar_error("DeepSeek recovery replay has no text");
                fragments.push_back(transfer::move(text));
            } else {
                stop = true;
                break;
            }
        }
    }
    std::string out;
    for (auto it = fragments.rbegin(); it != fragments.rend(); ++it)
        out += *it;
    return out;
}
// The model owns accepted replay adaptation, while the Messages decoder
// owns the raw shape grammar. Retain the raw source only when semantics
// changed; the effective payload is the one and only future wire authority.
using AcceptedPartsAccess = lease::access::shared_access<std::vector<ir::Part> const>;
ir::Result<ir::Replay> bind_messages_replay(ir::Replay replay, AcceptedPartsAccess accepted,
                                            bool adapted) {
    if (replay.shape.value != "anthropic_messages" || !replay.payload.is_object() ||
        replay.payload.size() != 1 || !replay.payload.contains("content") ||
        !replay.payload.at("content").is_array())
        return grammar_error("DeepSeek missing Messages replay");
    struct Inventory {
        std::vector<ir::ToolCall> calls;
        std::string text;
    };
    auto inventory = accepted.read([adapted](std::span<ir::Part const> parts) {
        Inventory result;
        for (auto part = parts.begin(); part != parts.end(); ++part) {
            if (std::holds_alternative<ir::ToolCall>(*part))
                result.calls.emplace_back(std::get<ir::ToolCall>(*part));
            else if (adapted && std::holds_alternative<ir::Text>(*part))
                result.text += std::get<ir::Text>(*part).text;
        }
        return result;
    });
    auto calls = std::exchange(inventory.calls, {});
    auto text = transfer::move(inventory).text;
    auto* blocks = &replay.payload.at("content");
    // Ordinary text/reasoning replays are already exactly the portable
    // accepted wire. No source copy, payload rewrite or text allocation.
    if (calls.empty()) {
        for (auto block = blocks->cbegin(); block != blocks->cend(); ++block)
            if (!block->is_object() || !block->contains("type") || block->at("type") == "tool_use")
                return grammar_error("DeepSeek replay inventory differs from acceptance");
        return replay;
    }
    auto original = replay.payload;
    bool changed = false;
    std::size_t index = 0;
    for (auto block = blocks->begin(); block != blocks->end(); ++block) {
        if (!block->is_object() || !block->contains("type"))
            return grammar_error("DeepSeek invalid replay block");
        if (block->at("type") != "tool_use")
            continue;
        if (index >= calls.size() || !block->contains("id") ||
            block->at("id") != calls[index].call_id || !block->contains("input") ||
            !block->contains("name"))
            return grammar_error("DeepSeek replay inventory differs from acceptance");
        auto call = std::exchange(calls[index++], {});
        if (block->at("name") != call.name)
            changed = true;
        auto input = block->at("input");
        if (input.is_string()) {
            auto parsed = ir::parse_json(input.get<std::string>());
            if (auto* value = std::get_if<ir::Json>(&parsed); value && value->is_object())
                wire_json::replace(&input, std::get<ir::Json>(transfer::move(parsed)));
        }
        if (!input.is_object() || nlohmann::json(input) != nlohmann::json(call.arguments))
            changed = true;
        wire_json::put(&*block, "name", std::exchange(call.name, {}));
        wire_json::put(&*block, "input", transfer::move(call).arguments);
    }
    if (index != calls.size()) {
        if (index || !adapted)
            return grammar_error("DeepSeek replay inventory differs from acceptance");
        auto content = ir::Json::array();
        for (auto block = blocks->begin(); block != blocks->end(); ++block)
            if (block->at("type") != "text")
                content.push_back(std::exchange(*block, {}));
        if (!text.empty())
            content.push_back({{"type", "text"}, {"text", transfer::move(text)}});
        for (auto call = calls.begin(); call != calls.end(); ++call)
            content.push_back({{"type", "tool_use"},
                               {"id", std::exchange(call->call_id, {})},
                               {"name", std::exchange(call->name, {})},
                               {"input", std::exchange(call->arguments, {})}});
        wire_json::put(&replay.payload, "content", transfer::move(content));
        changed = true;
    }
    if (changed && !replay.source_payload)
        replay.source_payload.emplace(transfer::move(original));
    return replay;
}
class DeepSeekStream final : public ResponseHook {
    BodyGate gate_;
    std::string recovery_, source_text_, source_reason_, deferred_;
    ProjectedParts projected_;
    std::map<std::string, ir::ToolCall, std::less<>> calls_;
    bool thinking_, structured_ = false, text_boundary_ = false, streamed_ = false;

    void part(ir::Part value) {
        projected_.append(transfer::move(value));
    }
    static void push(HookBatch* batch, Observation value) {
        if (std::holds_alternative<Activity>(batch->first))
            transfer::install(&batch->first, transfer::move(value));
        else
            batch->tail.push_back(transfer::move(value));
    }
    void safe_text(HookBatch* batch, std::string text, bool final = false) {
        auto safe = gate_.feed(transfer::move(text), final);
        if (!safe.empty()) {
            part(ir::Text{safe});
            push(batch, TextDelta{transfer::move(safe)});
        }
    }
    HookBatch text(std::string value) {
        HookBatch result;
        source_text_ += value;
        if (!recovery_.empty())
            return result;
        if (thinking_ && !structured_ && !text_boundary_) {
            deferred_ += value;
            auto close = deferred_.find("</think>");
            if (close == std::string::npos)
                return result;
            auto reason = deferred_.substr(0, close);
            if (reason.starts_with("<think>"))
                reason.erase(0, 7);
            value.assign(deferred_.substr(close + 8));
            deferred_.clear();
            text_boundary_ = true;
            if (!reason.empty()) {
                part(ir::Reasoning{reason});
                push(&result, ReasoningDelta{transfer::move(reason)});
            }
        }
        safe_text(&result, transfer::move(value));
        return result;
    }
    HookBatch reasoning(ReasoningDelta value) {
        HookBatch result;
        structured_ = true;
        source_reason_ += value.text;
        if (!value.text.empty() || value.redacted) {
            part(ir::Reasoning{value.text, value.redacted});
            push(&result, transfer::move(value));
        }
        if (!deferred_.empty()) {
            auto text = std::exchange(deferred_, {});
            safe_text(&result, transfer::move(text));
        }
        return result;
    }
    HookBatch tool(ir::ToolCall call) {
        if (calls_.contains(call.call_id))
            return {};
        calls_.emplace(call.call_id, call);
        part(call);
        return {ToolDelta{transfer::move(call)}, {}};
    }
    HookBatch fail(Completed completed, std::string diagnostic) {
        if (completed.response)
            completed.evidence.usage.emplace(completed.response->usage);
        return {Failure{FailureKind::protocol,
                        Extent::submitted,
                        transfer::move(diagnostic),
                        {},
                        nullptr,
                        ir::ErrorKind::schema,
                        std::exchange(completed.evidence, {}),
                        transfer::move(completed).diagnostic_frames},
                {}};
    }
    HookBatch finish(Completed completed) {
        if (!completed.response)
            return fail(transfer::move(completed), "DeepSeek missing typed response");
        auto const* source = completed.response.get();
        auto const* original = &source->message;
        std::string cumulative_text, cumulative_reason;
        std::vector<ir::Reasoning> existing_reason;
        HookBatch result;
        // A non-streaming shape publishes only Completed. The same lexical
        // fold consumes its parts in order; it never emits pre-join receipts.
        for (auto p = original->parts.cbegin(); p != original->parts.cend(); ++p) {
            if (auto* value = std::get_if<ir::Text>(&*p)) {
                cumulative_text += value->text;
                if (!streamed_)
                    (void)text(value->text);
            } else if (auto* value = std::get_if<ir::Reasoning>(&*p)) {
                cumulative_reason += value->text;
                existing_reason.emplace_back(value->text, value->redacted);
                if (!streamed_)
                    (void)reasoning({value->text, value->redacted});
            } else if (auto* value = std::get_if<ir::ToolCall>(&*p)) {
                if (!streamed_)
                    (void)tool(*value);
            } else
                return fail(transfer::move(completed),
                            "DeepSeek unsupported semantic response part");
        }
        if (!cumulative_text.starts_with(source_text_) ||
            !cumulative_reason.starts_with(source_reason_))
            return fail(transfer::move(completed), "DeepSeek stream diverged from terminal");
        if (!recovery_.empty()) {
            // A continuation is provider-private until the whole envelope closes.
            deferred_.clear();
        } else {
            auto remaining = std::exchange(deferred_, {});
            remaining += cumulative_text.substr(source_text_.size());
            safe_text(&result, transfer::move(remaining), true);
        }
        auto reason_tail = cumulative_reason.substr(source_reason_.size());
        if (!reason_tail.empty())
            part(ir::Reasoning{transfer::move(reason_tail)});
        for (auto p = original->parts.cbegin(); p != original->parts.cend(); ++p)
            if (auto* value = std::get_if<ir::ToolCall>(&*p);
                value && !calls_.contains(value->call_id)) {
                auto receipt = tool(*value);
                if (streamed_)
                    push(&result, transfer::move(receipt).first);
            }

        bool hidden = gate_.hidden() || !recovery_.empty();
        // The terminal is immutable. Keep provider evidence and replay
        // metadata, but build semantic parts only once.
        auto rebuild = hidden && source->finish_reason != ir::Finish::length;
        ir::Message message{original->role,
                            rebuild ? std::vector<ir::Part>{} : projected_.take(),
                            original->message_id,
                            ir::State::complete,
                            original->semantic_kind,
                            original->prompt_region,
                            original->replay,
                            original->metadata,
                            original->instruction_scope,
                            original->owner,
                            original->controls};
        ir::Response candidate{
            transfer::move(message),         source->finish_reason,          source->usage,
            source->provider_response_count, source->provider_generation_id, source->returned_model,
            source->actual_provider,         source->service_tier,           source->attempt_ids,
            source->reasoning_context};
        if (hidden && candidate.finish_reason == ir::Finish::length) {
            candidate.message.controls.recovery_replay = ir::RecoveryReplay::preserve;
        } else if (hidden) {
            if (candidate.finish_reason != ir::Finish::stop &&
                candidate.finish_reason != ir::Finish::tool_calls)
                return fail(transfer::move(completed),
                            "DeepSeek protocol in unsuccessful response");
            auto parsed = parse_envelope(recovery_ + cumulative_text, !calls_.empty());
            if (auto* error = std::get_if<ir::Error>(&parsed))
                return fail(transfer::move(completed), std::string(error->diagnostic));
            auto envelope = std::get<0>(transfer::move(parsed));
            auto split = split_prefix(std::exchange(envelope.prefix, {}), thinking_,
                                      !existing_reason.empty());
            if (auto* error = std::get_if<ir::Error>(&split))
                return fail(transfer::move(completed), std::string(error->diagnostic));
            auto prefix = std::get<0>(transfer::move(split));
            for (auto reason : transfer::Drain{transfer::move(existing_reason)})
                candidate.message.parts.emplace_back(transfer::move(reason));
            if (recovery_.empty()) {
                if (!prefix.reasoning.empty())
                    candidate.message.parts.emplace_back(
                        ir::Reasoning{std::exchange(prefix.reasoning, {})});
                if (!prefix.text.empty())
                    candidate.message.parts.emplace_back(ir::Text{transfer::move(prefix).text});
            }
            if (calls_.empty()) {
                auto id = candidate.message.message_id;
                std::erase(id, '-');
                std::size_t index = 0;
                for (auto invocation : transfer::Drain{std::exchange(envelope.calls, {})}) {
                    ir::ToolCall call{"call_ds_" + id + "_" + std::to_string(index++),
                                      std::exchange(invocation.name, {}),
                                      transfer::move(invocation).arguments};
                    if (streamed_)
                        push(&result, ToolDelta{call});
                    candidate.message.parts.emplace_back(transfer::move(call));
                }
                candidate.message.owner.protocol_adaptation.emplace<bool>(true);
            } else {
                // Preserve native provider order rather than the lookup map order.
                for (auto p : transfer::Drain{projected_.take()})
                    if (std::holds_alternative<ir::ToolCall>(p))
                        candidate.message.parts.push_back(transfer::move(p));
            }
            candidate.finish_reason = ir::Finish::tool_calls;
        } else {
            if (candidate.message.parts.empty())
                return fail(transfer::move(completed), "DeepSeek response has no semantic parts");
        }
        if (candidate.message.replay) {
            bool adapted = candidate.message.owner.protocol_adapted();
            auto replay = bind_messages_replay(
                *std::exchange(candidate.message.replay, std::nullopt),
                lease::access::make_ro(std::as_const(candidate.message.parts)), adapted);
            if (auto* error = std::get_if<ir::Error>(&replay))
                return fail(transfer::move(completed), std::string(error->diagnostic));
            candidate.message.replay.emplace(std::get<0>(transfer::move(replay)));
        }
        auto sealed = ir::NativeValues::seal_response(transfer::move(candidate));
        if (auto* error = std::get_if<ir::Error>(&sealed))
            return fail(transfer::move(completed), std::string(error->diagnostic));
        auto response = std::get<0>(transfer::move(sealed));
        auto proof = response->message.replay ? ReplayProof::exact : ReplayProof::unproven;
        Completed normalized{transfer::move(response), proof, std::exchange(completed.evidence, {}),
                             transfer::move(completed).diagnostic_frames};
        if (!streamed_)
            return {transfer::move(normalized), {}};
        push(&result, transfer::move(normalized));
        return result;
    }

  public:
    DeepSeekStream(bool thinking, std::string prefix)
        : recovery_(transfer::move(prefix)), thinking_(thinking) {}
    HookBatch observe(Observation value) noexcept override {
        if (auto* received = std::get_if<TextDelta>(&value)) {
            streamed_ = true;
            return text(std::exchange(received->text, {}));
        }
        if (std::holds_alternative<ReasoningDelta>(value)) {
            streamed_ = true;
            return reasoning(std::get<ReasoningDelta>(transfer::move(value)));
        }
        if (std::holds_alternative<ToolDelta>(value)) {
            streamed_ = true;
            return tool(std::get<ToolDelta>(transfer::move(value)).call);
        }
        if (auto* committed = std::get_if<ItemCommitted>(&value)) {
            if (committed->kind != ItemKind::tool_call)
                return {};
        }
        if (std::holds_alternative<Completed>(value))
            return finish(std::get<Completed>(transfer::move(value)));
        return {transfer::move(value), {}};
    }
};
struct RecoveryMachine final : jacquard::DeepSeekRecoveryPhase::Machine<RecoveryMachine> {

    using Hooks = jacquard::overload<jacquard::no_hook, jacquard::allow_all>;
};
static_assert(RecoveryMachine::validate_rulebook());

// The comparison shares the response hook's own semantic normalization.
// JSON objects compare by members rather than insertion order. Only a
// rare provider-private replay fragment transfers the raw and safe values.
bool same_parts(std::vector<ir::Part> first, std::vector<ir::Part> second) {
    auto normalized = [](std::vector<ir::Part> source) {
        ProjectedParts result;
        for (auto part : transfer::Drain{transfer::move(source)})
            result.append(transfer::move(part));
        return result.take();
    };
    auto left = normalized(transfer::move(first));
    auto right = normalized(transfer::move(second));
    if (left.size() != right.size())
        return false;
    for (std::size_t i = 0; i < left.size(); ++i) {
        if (left[i].index() != right[i].index())
            return false;
        if (auto* text = std::get_if<ir::Text>(&left[i])) {
            if (text->text != std::get<ir::Text>(right[i]).text)
                return false;
        } else if (auto* reason = std::get_if<ir::Reasoning>(&left[i])) {
            auto const* other = &std::get<ir::Reasoning>(right[i]);
            if (reason->text != other->text || reason->redacted != other->redacted)
                return false;
        } else if (auto* call = std::get_if<ir::ToolCall>(&left[i])) {
            auto const* other = &std::get<ir::ToolCall>(right[i]);
            if (call->call_id != other->call_id || call->name != other->name ||
                nlohmann::json(call->arguments) != nlohmann::json(other->arguments))
                return false;
        } else
            return false;
    }
    return true;
}
bool safe_fragment(ReplayReviewInput input, bool continued, bool thinking) {
    ir::Response raw{
        {ir::Role::assistant, std::exchange(input.raw, {}), std::exchange(input.message_id, {})},
        ir::Finish::length,
        {}};
    auto sealed = ir::NativeValues::seal_response(transfer::move(raw));
    if (!std::holds_alternative<ir::ResponseRef>(sealed))
        return false;
    // This is a pure length projection. Nonempty prior context indicates
    // that a preceding, already proved fragment reserved the body grammar.
    DeepSeekStream review(thinking, continued ? "prior-proved-fragment" : "");
    auto result = review.observe(Completed{std::get<0>(transfer::move(sealed))});
    auto* complete = std::get_if<Completed>(&result.first);
    if (!complete || !complete->response || !result.tail.empty())
        return false;
    auto* message = &complete->response->message;
    return message->controls.recovery_replay == ir::RecoveryReplay::preserve &&
           same_parts(message->parts, transfer::move(input).accepted);
}
struct NormalizedReplay {
    std::vector<ir::Part> parts;
    bool hidden, adapted;
};
ir::Result<NormalizedReplay> normalize_replay_parts(std::string id, std::vector<ir::Part> parts,
                                                    ir::Finish finish, bool thinking,
                                                    std::string prefix = {}) {
    ir::Response raw{{ir::Role::assistant, transfer::move(parts), transfer::move(id)}, finish, {}};
    auto sealed = ir::NativeValues::seal_response(transfer::move(raw));
    if (std::holds_alternative<ir::Error>(sealed))
        return std::get<ir::Error>(sealed);
    DeepSeekStream review(thinking, transfer::move(prefix));
    auto result = review.observe(Completed{std::get<0>(transfer::move(sealed))});
    auto* complete = std::get_if<Completed>(&result.first);
    if (!complete || !complete->response || !result.tail.empty())
        return grammar_error("DeepSeek replay normalization refused");
    auto message = std::get<Completed>(result.first).response->message;
    bool hidden = message.controls.recovery_replay == ir::RecoveryReplay::preserve;
    bool adapted = message.owner.protocol_adapted();
    return NormalizedReplay{transfer::move(message).parts, hidden, adapted};
}
std::string raw_body(std::vector<ir::Part> parts) {
    std::string text;
    for (auto part = parts.cbegin(); part != parts.cend(); ++part)
        if (auto* value = std::get_if<ir::Text>(&*part))
            text += value->text;
    return text;
}
// A merged message takes the first attempt's message identity. Synthetic
// call IDs came from the last attempt, which is not present in raw wire.
// The accepted typed inventory supplies those IDs (never diagnostic raw
// text); the normalized source must still match every name and argument.
ir::Status align_merged_calls(std::vector<ir::Part>* parts, std::vector<ir::Part> accepted) {
    std::vector<ir::ToolCall> calls;
    for (auto p : transfer::Drain{transfer::move(accepted)})
        if (std::holds_alternative<ir::ToolCall>(p))
            calls.push_back(std::get<ir::ToolCall>(transfer::move(p)));
    std::size_t index = 0;
    for (auto part = parts->begin(); part != parts->end(); ++part)
        if (auto* call = std::get_if<ir::ToolCall>(&*part)) {
            if (index >= calls.size() || call->name != calls[index].name ||
                nlohmann::json(call->arguments) != nlohmann::json(calls[index].arguments))
                return grammar_error("DeepSeek merged replay tool semantics changed");
            auto suffix = "_" + std::to_string(index);
            if (!calls[index].call_id.starts_with("call_ds_") ||
                !calls[index].call_id.ends_with(suffix) ||
                calls[index].call_id.size() <= 8 + suffix.size())
                return grammar_error("DeepSeek merged replay call identity");
            call->call_id.assign(std::exchange(calls[index++].call_id, {}));
        }
    if (index != calls.size())
        return grammar_error("DeepSeek merged replay inventory changed");
    return {};
}
bool prove_accepted_replay(AcceptedReplayInput input, bool thinking) {
    if (!input.exact_endpoint)
        return false;
    if (input.source.empty()) {
        auto result = normalize_replay_parts(input.message_id, std::exchange(input.effective, {}),
                                             ir::Finish::stop, thinking);
        if (auto* normalized = std::get_if<NormalizedReplay>(&result))
            return same_parts(std::exchange(normalized->parts, {}),
                              std::exchange(input.accepted, {}));
        return false;
    }
    if (!input.merged_source && input.source.size() != 1)
        return false;
    // Reconstruct accepted payload *and* semantics from every original
    // attempt. A diagnostic source cannot authorize altered effective wire.
    std::vector<ir::Part> semantic;
    auto contents = ir::Json::array();
    std::string prefix;
    for (std::size_t index = 0; index < input.source.size(); ++index) {
        auto attempt = std::exchange(input.source[index], {});
        auto final = index + 1 == input.source.size();
        auto text = raw_body(attempt.parts);
        auto normalized =
            normalize_replay_parts(input.message_id, std::exchange(attempt.parts, {}),
                                   final ? ir::Finish::stop : ir::Finish::length, thinking, prefix);
        if (!std::holds_alternative<NormalizedReplay>(normalized))
            return false;
        auto value = std::get<NormalizedReplay>(transfer::move(normalized));
        if (input.merged_source && final && value.adapted &&
            align_merged_calls(&value.parts, input.accepted))
            return false;
        auto bound =
            bind_messages_replay({input.replay.shape,
                                  input.replay.endpoint_id,
                                  input.replay.model_id,
                                  transfer::move(attempt).payload,
                                  {}},
                                 lease::access::make_ro(std::as_const(value.parts)), value.adapted);
        auto* replay = std::get_if<ir::Replay>(&bound);
        if (!replay)
            return false;
        auto* blocks = &replay->payload.at("content");
        for (auto block = blocks->begin(); block != blocks->end(); ++block)
            contents.push_back(std::exchange(*block, {}));
        for (auto part : transfer::Drain{std::exchange(value.parts, {})})
            if (final || !std::holds_alternative<ir::ToolCall>(part))
                semantic.push_back(transfer::move(part));
        if (value.hidden)
            prefix += text;
        else
            prefix.clear();
    }
    return ir::Json{{"content", transfer::move(contents)}} == input.replay.payload &&
           same_parts(transfer::move(semantic), std::exchange(input.accepted, {}));
}
class DeepSeekReplayReview final : public ReplayReview {
    RecoveryMachine phase_;

  public:
    std::unique_ptr<ReplayReview> clone() const noexcept override {
        return std::make_unique<DeepSeekReplayReview>(*this);
    }
    ir::Status consume(ReplayReviewInput input) noexcept override {
        using Event = RecoveryMachine::Event;
        using State = RecoveryMachine::State;
        if (!input.hidden_fragment) {
            bool ok = input.continuation && input.role == ir::Role::user
                          ? phase_.dispatch<Event::Continuation>()
                          : phase_.dispatch<Event::OrdinaryMessage>();
            return ok ? ir::Status{}
                      : ir::Status{grammar_error("DeepSeek private replay chain interrupted")};
        }
        auto phase = phase_.state();
        if (!input.exact_endpoint || input.role != ir::Role::assistant ||
            input.region == ir::Region::stable_system ||
            input.region == ir::Region::settled_history ||
            (phase != State::Ordinary && phase != State::Ready))
            return grammar_error("DeepSeek private replay chain authority");
        // First fragments may have been produced with either supported
        // thinking setting. Their *exact accepted semantic parts* must match
        // the hook's projection; a marker by itself proves nothing.
        bool continued = phase == State::Ready;
        if (!safe_fragment(input, continued, false) &&
            !safe_fragment(transfer::move(input), continued, true))
            return grammar_error("DeepSeek private replay semantic mismatch");
        if (!phase_.dispatch<Event::RecoveryFragment>())
            return grammar_error("DeepSeek private replay phase refused");
        return {};
    }
    ir::Status finish() const noexcept override {
        auto review = phase_;
        if (!review.dispatch<RecoveryMachine::Event::Seal>())
            return grammar_error("DeepSeek private replay requires continuation instruction");
        return {};
    }
};
class DeepSeekHooks final : public ModelResponseHooks {
  public:
    ir::Result<ir::Json> normalize_tool_input(std::string name,
                                              ir::Json value) const noexcept override {
        return normalize_input(transfer::move(name), transfer::move(value));
    }
    bool requires_reasoning_signature() const noexcept override {
        return false;
    }
    std::unique_ptr<ReplayReview> replay_review() const noexcept override {
        return std::make_unique<DeepSeekReplayReview>();
    }
    ir::Status verify_accepted_replay(AcceptedReplayInput input) const noexcept override {
        if (prove_accepted_replay(input, false) ||
            prove_accepted_replay(transfer::move(input), true))
            return {};
        return grammar_error("DeepSeek accepted replay differs from source or semantics");
    }
    HookStart start(ir::RequestRef request) const noexcept override {
        auto prefix = recovery_prefix(request);
        if (auto* error = std::get_if<ir::Error>(&prefix))
            return hook_failure(std::string(error->diagnostic), Extent::not_submitted);
        bool thinking =
            request->policy.thinking_level && *request->policy.thinking_level != ir::Thinking::off;
        return std::unique_ptr<ResponseHook>(
            std::make_unique<DeepSeekStream>(thinking, std::get<0>(transfer::move(prefix))));
    }
};
class DeepSeekAssembler final : public ModelAssembler {
  public:
    BindingPolicy describe_binding(BindingPolicyQuery query) const noexcept override {
        return assembly::binding::compile(transfer::move(query), false, false, true);
    }
    CacheLifetime describe_cache(CacheLifetimeQuery query) const noexcept override {
        return assembly::builtin_cache_lifetime(transfer::move(query));
    }

    ServiceBinding bind(EndpointConfig config, IoPorts ports, std::unique_ptr<ShapeFactory> shape,
                        StrategyAccess strategy) noexcept override {
        if (!shape || config.model_id.empty() || config.base_url.empty())
            return {{RegistryCode::invalid_identity}};
        // This model image currently certifies the Messages raw tool grammar.
        if (config.shape.value != "anthropic_messages")
            return {{RegistryCode::bind_refused}};
        static const DeepSeekHooks hooks;
        ModelResponseHooks const* hooks_view = &hooks;
        static const auto hooks_root = lease::access::make_ro(*hooks_view);
        config.strategy.emplace(transfer::move(strategy));
        config.response_hooks.emplace(hooks_root);
        return api_key::bind(transfer::move(config), transfer::move(ports), transfer::move(shape));
    }
};
ModelAssembler* create() noexcept {
    return storage::try_owner<DeepSeekAssembler>().release();
}
void destroy(ModelAssembler* value) noexcept {
    std::unique_ptr<ModelAssembler> retired(value);
}
}
}
extern "C" [[gnu::visibility("default")]] pal::native_v1::model::ModelAssemblyV1 const*
pal_model_assembly_v1() noexcept {
    using namespace pal::native_v1::model;
    static constexpr ModelAssemblyV1 descriptor{module_abi, sizeof(ModelAssemblyV1),
                                                "deepseek_assembly", create, destroy};
    return &descriptor;
}
