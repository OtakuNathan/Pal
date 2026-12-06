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
    return {FailureKind::protocol, extent, std::move(diagnostic), {}, nullptr,
            ir::ErrorKind::schema};
}
void add_part(lease::access::exclusive_access<std::vector<ir::Part>> parts, ir::Part part) {
    parts.write([part = std::move(part)](auto& values) mutable {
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
        values.push_back(std::move(part));
    });
}
std::string replay_text(ir::MessageView message) {
    if (!message.replay)
        return {};
    // Provider-private recovery data is read only from its own replay.
    return message.read_replay([](ir::Replay const& replay) -> std::string {
        if (!replay.payload.is_object())
            return {};
        auto field_text = [](ir::Json const& node, char const* field) {
            if (!node.is_object())
                return std::string{};
            auto value = node.find(field);
            return value != node.end() && value->is_string() ? value->get<std::string>()
                                                             : std::string{};
        };
        std::string text;
        if (replay.shape.value == "anthropic_messages") {
            auto content = replay.payload.find("content");
            if (content != replay.payload.end() && content->is_array())
                for (auto const& block : *content)
                    if (field_text(block, "type") == "text")
                        text += field_text(block, "text");
        } else if (replay.shape.value == "openai_completion") {
            auto raw = replay.payload.find("message");
            if (raw != replay.payload.end())
                text = field_text(*raw, "content");
        } else if (replay.shape.value == "openai_response") {
            auto output = replay.payload.find("output");
            if (output != replay.payload.end() && output->is_array())
                for (auto const& item : *output)
                    if (field_text(item, "type") == "message") {
                        auto content = item.find("content");
                        if (content != item.end() && content->is_array())
                            for (auto const& block : *content) {
                                auto kind = field_text(block, "type");
                                if (kind == "output_text")
                                    text += field_text(block, "text");
                                else if (kind == "refusal")
                                    text += field_text(block, "refusal");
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
            auto message = (*it)[n - 1];
            if (!checked) {
                checked = true;
                if (message.semantic_kind != "output_continuation")
                    return std::string{};
            }
            if (message.role == ir::Role::user && message.semantic_kind == "output_continuation")
                continue;
            if (message.role == ir::Role::assistant &&
                message.metadata.is_true("preserve_replay_for_output_recovery")) {
                auto text = replay_text(message);
                if (text.empty())
                    return grammar_error("DeepSeek recovery replay has no text");
                fragments.push_back(std::move(text));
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
    auto inventory = accepted.read([adapted](auto const& parts) {
        Inventory value;
        for (auto const& part : parts) {
            if (auto* call = std::get_if<ir::ToolCall>(&part))
                value.calls.push_back(*call);
            else if (adapted)
                if (auto* text = std::get_if<ir::Text>(&part))
                    value.text += text->text;
        }
        return value;
    });
    auto calls = std::move(inventory.calls);
    auto text = std::move(inventory.text);
    // Ordinary text/reasoning replays are already exactly the portable
    // accepted wire. No source copy, payload rewrite or text allocation.
    if (calls.empty()) {
        for (auto const& block : replay.payload.at("content"))
            if (!block.is_object() || !block.contains("type") || block.at("type") == "tool_use")
                return grammar_error("DeepSeek replay inventory differs from acceptance");
        return replay;
    }
    auto original = replay.payload;
    bool changed = false;
    std::size_t index = 0;
    for (auto& block : replay.payload.at("content")) {
        if (!block.is_object() || !block.contains("type"))
            return grammar_error("DeepSeek invalid replay block");
        if (block.at("type") != "tool_use")
            continue;
        if (index >= calls.size() || !block.contains("id") ||
            block.at("id") != calls[index].call_id || !block.contains("input") ||
            !block.contains("name"))
            return grammar_error("DeepSeek replay inventory differs from acceptance");
        auto call = std::move(calls[index++]);
        if (block.at("name") != call.name)
            changed = true;
        auto input = block.at("input");
        if (input.is_string()) {
            auto parsed = ir::parse_json(input.get<std::string>());
            if (auto* value = std::get_if<ir::Json>(&parsed); value && value->is_object())
                input = std::move(*value);
        }
        if (!input.is_object() || nlohmann::json(input) != nlohmann::json(call.arguments))
            changed = true;
        block["name"] = std::move(call.name);
        block["input"] = std::move(call.arguments);
    }
    if (index != calls.size()) {
        if (index || !adapted)
            return grammar_error("DeepSeek replay inventory differs from acceptance");
        auto content = ir::Json::array();
        for (auto& block : replay.payload.at("content"))
            if (block.at("type") != "text")
                content.push_back(std::move(block));
        if (!text.empty())
            content.push_back({{"type", "text"}, {"text", std::move(text)}});
        for (auto& call : calls)
            content.push_back({{"type", "tool_use"},
                               {"id", std::move(call.call_id)},
                               {"name", std::move(call.name)},
                               {"input", std::move(call.arguments)}});
        replay.payload["content"] = std::move(content);
        changed = true;
    }
    if (changed && !replay.source_payload)
        replay.source_payload = std::move(original);
    return replay;
}
class DeepSeekStream final : public ResponseHook {
    BodyGate gate_;
    std::string recovery_, source_text_, source_reason_, deferred_;
    std::vector<ir::Part> projected_;
    std::map<std::string, ir::ToolCall, std::less<>> calls_;
    bool thinking_, structured_ = false, text_boundary_ = false, streamed_ = false;

    void part(ir::Part value) {
        add_part(lease::access::make_rw(projected_), std::move(value));
    }
    static HookBatch push(HookBatch batch, Observation value) {
        if (std::holds_alternative<Activity>(batch.first))
            batch.first = std::move(value);
        else
            batch.tail.push_back(std::move(value));
        return batch;
    }
    HookBatch safe_text(HookBatch result, std::string text, bool final = false) {
        auto safe = gate_.feed(std::move(text), final);
        if (!safe.empty()) {
            part(ir::Text{safe});
            result = push(std::move(result), TextDelta{std::move(safe)});
        }
        return result;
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
            value = deferred_.substr(close + 8);
            deferred_.clear();
            text_boundary_ = true;
            if (!reason.empty()) {
                part(ir::Reasoning{reason});
                result = push(std::move(result), ReasoningDelta{std::move(reason)});
            }
        }
        result = safe_text(std::move(result), std::move(value));
        return result;
    }
    HookBatch reasoning(ReasoningDelta value) {
        HookBatch result;
        structured_ = true;
        source_reason_ += value.text;
        if (!value.text.empty() || value.redacted) {
            part(ir::Reasoning{value.text, value.redacted});
            result = push(std::move(result), std::move(value));
        }
        if (!deferred_.empty()) {
            auto text = std::exchange(deferred_, {});
            result = safe_text(std::move(result), std::move(text));
        }
        return result;
    }
    HookBatch tool(ir::ToolCall call) {
        if (calls_.contains(call.call_id))
            return {};
        calls_.emplace(call.call_id, call);
        part(call);
        return {ToolDelta{std::move(call)}, {}};
    }
    HookBatch fail(Completed completed, std::string diagnostic) {
        auto failed = hook_failure(std::move(diagnostic));
        failed.evidence = std::move(completed.evidence);
        if (completed.response)
            failed.evidence.usage = completed.response->usage;
        failed.diagnostic_frames = std::move(completed.diagnostic_frames);
        return {std::move(failed), {}};
    }
    HookBatch finish(Completed completed) {
        if (!completed.response)
            return fail(std::move(completed), "DeepSeek missing typed response");
        auto candidate = *completed.response;
        std::string cumulative_text, cumulative_reason;
        std::vector<ir::Reasoning> existing_reason;
        HookBatch result;
        // A non-streaming shape publishes only Completed. The same lexical
        // fold consumes its parts in order; it never emits pre-join receipts.
        for (auto const& p : candidate.message.parts) {
            if (auto* value = std::get_if<ir::Text>(&p)) {
                cumulative_text += value->text;
                if (!streamed_)
                    (void)text(value->text);
            } else if (auto* value = std::get_if<ir::Reasoning>(&p)) {
                cumulative_reason += value->text;
                existing_reason.push_back(*value);
                if (!streamed_)
                    (void)reasoning({value->text, value->redacted});
            } else if (auto* value = std::get_if<ir::ToolCall>(&p)) {
                if (!streamed_)
                    (void)tool(*value);
            } else
                return fail(std::move(completed), "DeepSeek unsupported semantic response part");
        }
        if (!cumulative_text.starts_with(source_text_) ||
            !cumulative_reason.starts_with(source_reason_))
            return fail(std::move(completed), "DeepSeek stream diverged from terminal");
        if (!recovery_.empty()) {
            // A continuation is provider-private until the whole envelope closes.
            deferred_.clear();
        } else {
            auto remaining = std::exchange(deferred_, {});
            remaining += cumulative_text.substr(source_text_.size());
            result = safe_text(std::move(result), std::move(remaining), true);
        }
        auto reason_tail = cumulative_reason.substr(source_reason_.size());
        if (!reason_tail.empty())
            part(ir::Reasoning{std::move(reason_tail)});
        for (auto const& p : candidate.message.parts)
            if (auto* value = std::get_if<ir::ToolCall>(&p);
                value && !calls_.contains(value->call_id)) {
                auto receipt = tool(*value);
                if (streamed_)
                    result = push(std::move(result), std::move(receipt.first));
            }

        bool hidden = gate_.hidden() || !recovery_.empty();
        candidate.message.state = ir::State::complete;
        if (hidden && candidate.finish_reason == ir::Finish::length) {
            candidate.message.parts = std::move(projected_);
            candidate.message.metadata["preserve_replay_for_output_recovery"] = true;
        } else if (hidden) {
            if (candidate.finish_reason != ir::Finish::stop &&
                candidate.finish_reason != ir::Finish::tool_calls)
                return fail(std::move(completed), "DeepSeek protocol in unsuccessful response");
            auto parsed = parse_envelope(recovery_ + cumulative_text, !calls_.empty());
            if (auto* error = std::get_if<ir::Error>(&parsed))
                return fail(std::move(completed), std::string(error->diagnostic));
            auto envelope = std::move(std::get<0>(parsed));
            auto split =
                split_prefix(std::move(envelope.prefix), thinking_, !existing_reason.empty());
            if (auto* error = std::get_if<ir::Error>(&split))
                return fail(std::move(completed), std::string(error->diagnostic));
            auto prefix = std::move(std::get<0>(split));
            candidate.message.parts.clear();
            for (auto& reason : existing_reason)
                candidate.message.parts.emplace_back(std::move(reason));
            if (recovery_.empty()) {
                if (!prefix.reasoning.empty())
                    candidate.message.parts.emplace_back(
                        ir::Reasoning{std::move(prefix.reasoning)});
                if (!prefix.text.empty())
                    candidate.message.parts.emplace_back(ir::Text{std::move(prefix.text)});
            }
            if (calls_.empty()) {
                auto id = candidate.message.message_id;
                std::erase(id, '-');
                std::size_t index = 0;
                for (auto& invocation : envelope.calls) {
                    ir::ToolCall call{"call_ds_" + id + "_" + std::to_string(index++),
                                      std::move(invocation.name), std::move(invocation.arguments)};
                    if (streamed_)
                        result = push(std::move(result), ToolDelta{call});
                    candidate.message.parts.emplace_back(std::move(call));
                }
                candidate.message.metadata["protocol_tool_inventory_adapted"] = true;
            } else {
                // Preserve native provider order rather than the lookup map order.
                for (auto& p : projected_)
                    if (std::holds_alternative<ir::ToolCall>(p))
                        candidate.message.parts.push_back(std::move(p));
            }
            candidate.finish_reason = ir::Finish::tool_calls;
        } else {
            candidate.message.parts = std::move(projected_);
            if (candidate.message.parts.empty())
                return fail(std::move(completed), "DeepSeek response has no semantic parts");
        }
        if (candidate.message.replay) {
            auto flag = candidate.message.metadata.find("protocol_tool_inventory_adapted");
            bool adapted =
                flag != candidate.message.metadata.end() && flag->is_boolean() && flag->get<bool>();
            auto replay = bind_messages_replay(
                std::move(*candidate.message.replay),
                lease::access::make_ro(std::as_const(candidate.message.parts)), adapted);
            if (auto* error = std::get_if<ir::Error>(&replay))
                return fail(std::move(completed), std::string(error->diagnostic));
            candidate.message.replay = std::move(std::get<0>(replay));
        }
        auto sealed = ir::NativeValues::seal_response(std::move(candidate));
        if (auto* error = std::get_if<ir::Error>(&sealed))
            return fail(std::move(completed), std::string(error->diagnostic));
        completed.response = std::move(std::get<0>(sealed));
        completed.replay =
            completed.response->message.replay ? ReplayProof::exact : ReplayProof::unproven;
        if (!streamed_)
            return {std::move(completed), {}};
        result = push(std::move(result), std::move(completed));
        return result;
    }

  public:
    DeepSeekStream(bool thinking, std::string prefix)
        : recovery_(std::move(prefix)), thinking_(thinking) {}
    HookBatch observe(Observation value) noexcept override {
        if (auto* received = std::get_if<TextDelta>(&value)) {
            streamed_ = true;
            return text(std::move(received->text));
        }
        if (auto* received = std::get_if<ReasoningDelta>(&value)) {
            streamed_ = true;
            return reasoning(std::move(*received));
        }
        if (auto* received = std::get_if<ToolDelta>(&value)) {
            streamed_ = true;
            return tool(std::move(received->call));
        }
        if (auto* committed = std::get_if<ItemCommitted>(&value)) {
            if (committed->kind != ItemKind::tool_call)
                return {};
        }
        if (auto* completed = std::get_if<Completed>(&value))
            return finish(std::move(*completed));
        return {std::move(value), {}};
    }
};
struct RecoveryMachine final : jacquard::DeepSeekRecoveryPhase::Machine<RecoveryMachine> {
    struct Rules {
        template <State F, Event E, State T>
        constexpr bool operator()(trans_t<F, E, T>, RecoveryMachine&) const noexcept {
            return true;
        }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
};
static_assert(RecoveryMachine::validate_rulebook());

// The comparison shares the response hook's own semantic normalization.
// JSON objects compare by members rather than insertion order. Only a
// rare provider-private replay fragment transfers the raw and safe values.
bool same_parts(std::vector<ir::Part> left, std::vector<ir::Part> right) {
    auto normalized = [](std::vector<ir::Part> source) {
        std::vector<ir::Part> result;
        for (auto& part : source)
            add_part(lease::access::make_rw(result), std::move(part));
        return result;
    };
    left = normalized(std::move(left));
    right = normalized(std::move(right));
    if (left.size() != right.size())
        return false;
    for (std::size_t i = 0; i < left.size(); ++i) {
        if (left[i].index() != right[i].index())
            return false;
        if (auto* text = std::get_if<ir::Text>(&left[i])) {
            if (text->text != std::get<ir::Text>(right[i]).text)
                return false;
        } else if (auto* reason = std::get_if<ir::Reasoning>(&left[i])) {
            auto const& other = std::get<ir::Reasoning>(right[i]);
            if (reason->text != other.text || reason->redacted != other.redacted)
                return false;
        } else if (auto* call = std::get_if<ir::ToolCall>(&left[i])) {
            auto const& other = std::get<ir::ToolCall>(right[i]);
            if (call->call_id != other.call_id || call->name != other.name ||
                nlohmann::json(call->arguments) != nlohmann::json(other.arguments))
                return false;
        } else
            return false;
    }
    return true;
}
bool safe_fragment(ReplayReviewInput input, bool continued, bool thinking) {
    ir::Response raw;
    raw.message.role = ir::Role::assistant;
    raw.message.message_id = std::move(input.message_id);
    raw.message.parts = std::move(input.raw);
    raw.finish_reason = ir::Finish::length;
    auto sealed = ir::NativeValues::seal_response(std::move(raw));
    if (!std::holds_alternative<ir::ResponseRef>(sealed))
        return false;
    // This is a pure length projection. Nonempty prior context indicates
    // that a preceding, already proved fragment reserved the body grammar.
    DeepSeekStream review(thinking, continued ? "prior-proved-fragment" : "");
    auto result = review.observe(Completed{std::move(std::get<0>(sealed))});
    auto* complete = std::get_if<Completed>(&result.first);
    if (!complete || !complete->response || !result.tail.empty())
        return false;
    auto& message = complete->response->message;
    auto flag = message.metadata.find("preserve_replay_for_output_recovery");
    return flag != message.metadata.end() && flag->is_boolean() && flag->get<bool>() &&
           same_parts(message.parts, std::move(input.accepted));
}
struct NormalizedReplay {
    std::vector<ir::Part> parts;
    bool hidden, adapted;
};
ir::Result<NormalizedReplay> normalize_replay_parts(std::string id, std::vector<ir::Part> parts,
                                                    ir::Finish finish, bool thinking,
                                                    std::string prefix = {}) {
    ir::Response raw;
    raw.message.role = ir::Role::assistant;
    raw.message.message_id = std::move(id);
    raw.message.parts = std::move(parts);
    raw.finish_reason = finish;
    auto sealed = ir::NativeValues::seal_response(std::move(raw));
    if (auto* error = std::get_if<ir::Error>(&sealed))
        return *error;
    DeepSeekStream review(thinking, std::move(prefix));
    auto result = review.observe(Completed{std::move(std::get<0>(sealed))});
    auto* complete = std::get_if<Completed>(&result.first);
    if (!complete || !complete->response || !result.tail.empty())
        return grammar_error("DeepSeek replay normalization refused");
    auto message = complete->response->message;
    bool hidden = message.metadata.contains("preserve_replay_for_output_recovery");
    bool adapted = message.metadata.contains("protocol_tool_inventory_adapted");
    return NormalizedReplay{std::move(message.parts), hidden, adapted};
}
std::string raw_body(std::vector<ir::Part> parts) {
    std::string text;
    for (auto& part : parts)
        if (auto* value = std::get_if<ir::Text>(&part))
            text += value->text;
    return text;
}
// A merged message takes the first attempt's message identity. Synthetic
// call IDs came from the last attempt, which is not present in raw wire.
// The accepted typed inventory supplies those IDs (never diagnostic raw
// text); the normalized source must still match every name and argument.
ir::Result<std::vector<ir::Part>> align_merged_calls(std::vector<ir::Part> parts,
                                                     std::vector<ir::Part> accepted) {
    std::vector<ir::ToolCall> calls;
    for (auto& p : accepted)
        if (auto* call = std::get_if<ir::ToolCall>(&p))
            calls.push_back(std::move(*call));
    std::size_t index = 0;
    for (auto& part : parts)
        if (auto* call = std::get_if<ir::ToolCall>(&part)) {
            if (index >= calls.size() || call->name != calls[index].name ||
                nlohmann::json(call->arguments) != nlohmann::json(calls[index].arguments))
                return grammar_error("DeepSeek merged replay tool semantics changed");
            auto suffix = "_" + std::to_string(index);
            if (!calls[index].call_id.starts_with("call_ds_") ||
                !calls[index].call_id.ends_with(suffix) ||
                calls[index].call_id.size() <= 8 + suffix.size())
                return grammar_error("DeepSeek merged replay call identity");
            call->call_id = std::move(calls[index++].call_id);
        }
    if (index != calls.size())
        return grammar_error("DeepSeek merged replay inventory changed");
    return parts;
}
bool prove_accepted_replay(AcceptedReplayInput input, bool thinking) {
    if (!input.exact_endpoint)
        return false;
    if (input.source.empty()) {
        auto result = normalize_replay_parts(input.message_id, std::move(input.effective),
                                             ir::Finish::stop, thinking);
        if (auto* normalized = std::get_if<NormalizedReplay>(&result))
            return same_parts(std::move(normalized->parts), std::move(input.accepted));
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
        auto attempt = std::move(input.source[index]);
        auto final = index + 1 == input.source.size();
        auto text = raw_body(attempt.parts);
        auto normalized =
            normalize_replay_parts(input.message_id, std::move(attempt.parts),
                                   final ? ir::Finish::stop : ir::Finish::length, thinking, prefix);
        auto* value = std::get_if<NormalizedReplay>(&normalized);
        if (!value)
            return false;
        if (input.merged_source && final && value->adapted) {
            auto aligned = align_merged_calls(std::move(value->parts), input.accepted);
            auto* parts = std::get_if<std::vector<ir::Part>>(&aligned);
            if (!parts)
                return false;
            value->parts = std::move(*parts);
        }
        auto bound = bind_messages_replay({input.replay.shape,
                                           input.replay.endpoint_id,
                                           input.replay.model_id,
                                           std::move(attempt.payload),
                                           {}},
                                          lease::access::make_ro(std::as_const(value->parts)),
                                          value->adapted);
        auto* replay = std::get_if<ir::Replay>(&bound);
        if (!replay)
            return false;
        for (auto& block : replay->payload.at("content"))
            contents.push_back(std::move(block));
        for (auto& part : value->parts)
            if (final || !std::holds_alternative<ir::ToolCall>(part))
                semantic.push_back(std::move(part));
        if (value->hidden)
            prefix += text;
        else
            prefix.clear();
    }
    return ir::Json{{"content", std::move(contents)}} == input.replay.payload &&
           same_parts(std::move(semantic), std::move(input.accepted));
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
            !safe_fragment(std::move(input), continued, true))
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
        return normalize_input(std::move(name), std::move(value));
    }
    bool requires_reasoning_signature() const noexcept override {
        return false;
    }
    std::unique_ptr<ReplayReview> replay_review() const noexcept override {
        return std::make_unique<DeepSeekReplayReview>();
    }
    ir::Status verify_accepted_replay(AcceptedReplayInput input) const noexcept override {
        if (prove_accepted_replay(input, false) || prove_accepted_replay(std::move(input), true))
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
            std::make_unique<DeepSeekStream>(thinking, std::move(std::get<0>(prefix))));
    }
};
class DeepSeekAssembler final : public ModelAssembler {
  public:
    BindingPolicy describe_binding(BindingPolicyQuery query) const noexcept override {
        return assembly::binding::compile(std::move(query));
    }
    CacheLifetime describe_cache(CacheLifetimeQuery query) const noexcept override {
        return assembly::builtin_cache_lifetime(std::move(query));
    }

    ServiceBinding bind(EndpointConfig config, IoPorts ports, std::unique_ptr<ShapeFactory> shape,
                        StrategyAccess strategy) noexcept override {
        if (!shape || config.model_id.empty() || config.base_url.empty())
            return {{RegistryCode::invalid_identity}};
        // This model image currently certifies the Messages raw tool grammar.
        if (config.shape.value != "anthropic_messages")
            return {{RegistryCode::bind_refused}};
        static const DeepSeekHooks hooks;
        static const auto hooks_root =
            lease::access::make_ro(static_cast<ModelResponseHooks const&>(hooks));
        config.strategy.emplace(std::move(strategy));
        config.response_hooks.emplace(hooks_root);
        return api_key::bind(std::move(config), std::move(ports), std::move(shape));
    }
};
ModelAssembler* create() noexcept {
    return new DeepSeekAssembler;
}
void destroy(ModelAssembler* value) noexcept {
    delete value;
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
