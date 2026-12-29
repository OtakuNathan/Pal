#pragma once
#include "../../include/pal_native/json_write.hpp"
#include <utility>
#include "../../include/pal_native/transfer.hpp"
#include "codec_values.hpp"
#include "anthropic_event_parser.hpp"
#include "responses_usage.hpp"
#define SM_DEF "anthropic_block_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::model::shapes {

inline DecodeStatus anthropic_call_header(ir::Json const* block) {
    PAL_DECODE_STATUS(
        require_fields_result(block, {"type", "id", "name", "input", "caller", "toolset_name"}));
    if (present(block, "caller")) {
        auto const* caller = &block->at("caller");
        PAL_DECODE_STATUS(require_fields_result(caller, {"type"}));
        PAL_DECODE_REQUIRE(caller->contains("type") && caller->at("type") == "direct",
                           "messages tool caller has no direct client authority");
    }
    PAL_DECODE_REQUIRE(!present(block, "toolset_name") ||
                           (block->at("toolset_name").is_string() &&
                            block->at("toolset_name").get_ref<std::string const&>().empty()),
                       "messages toolset is not bound to the client tool surface");
    PAL_DECODE_REQUIRE(block->contains("type") && block->at("type") == "tool_use" &&
                           block->contains("input"),
                       "invalid tool block");
    PAL_DECODE_TRY(id, required_text(block, "id"));
    PAL_DECODE_TRY(name, required_text(block, "name"));
    PAL_DECODE_REQUIRE(!blank(id) && !blank(name), "invalid tool block identity");
    return {};
}
inline DecodeResult<ir::ToolCall> anthropic_call(EndpointConfig const* config,
                                                 ir::Json const* block) {
    PAL_DECODE_STATUS(anthropic_call_header(block));
    PAL_DECODE_TRY(id, required_text(block, "id"));
    PAL_DECODE_TRY(name, required_text(block, "name"));
    if (config->response_hooks) {
        PAL_DECODE_TRY(normalized,
                       (*config->response_hooks)->normalize_tool_input(name, block->at("input")));
        return from_ir(typed_call_result(transfer::move(id), transfer::move(name),
                                         transfer::move(normalized)));
    }
    auto input = block->at("input");
    return from_ir(
        typed_call_result(transfer::move(id), transfer::move(name), transfer::move(input)));
}
inline DecodeStatus anthropic_thinking(EndpointConfig const* config, ir::Json const* block,
                                       bool open) {
    PAL_DECODE_STATUS(require_fields_result(block, {"type", "thinking", "signature"}));
    PAL_DECODE_REQUIRE(block->contains("thinking") && block->at("thinking").is_string(),
                       "invalid thinking text");
    PAL_DECODE_REQUIRE(!present(block, "signature") || block->at("signature").is_string(),
                       "invalid thinking signature");
    PAL_DECODE_REQUIRE(open ||
                           (config->response_hooks &&
                            !(*config->response_hooks)->requires_reasoning_signature()) ||
                           (present(block, "signature") &&
                            !blank(block->at("signature").get_ref<std::string const&>())),
                       "thinking block has no provider signature");
    return {};
}
inline DecodeStatus anthropic_redacted(ir::Json const* block) {
    PAL_DECODE_STATUS(require_fields_result(block, {"type", "data"}));
    PAL_DECODE_TRY(data, required_text(block, "data"));
    PAL_DECODE_REQUIRE(!blank(data), "empty redacted thinking");
    return {};
}
inline DecodeStatus anthropic_citation(ir::Json const* citation) {
    PAL_DECODE_TRY(type, required_text(citation, "type"));
    PAL_DECODE_REQUIRE(official_wire::AnthropicCitation::match(type),
                       "unknown messages citation type");
    return {};
}
inline DecodeStatus anthropic_text_block(ir::Json const* block) {
    PAL_DECODE_STATUS(require_fields_result(block, {"type", "text", "citations"}));
    if (present(block, "citations")) {
        PAL_DECODE_REQUIRE(block->at("citations").is_array(), "invalid messages citations");
        {
            auto const* list_citation = &block->at("citations");
            for (auto citation = list_citation->cbegin(); citation != list_citation->cend();
                 ++citation)
                PAL_DECODE_STATUS(anthropic_citation(&*citation));
        }
    }
    return {};
}
inline DecodeStatus anthropic_terminal_metadata(SemanticDraftCore* draft, ir::Json value,
                                                bool stop_details) {
    if (value.is_null())
        return {};
    PAL_DECODE_REQUIRE(value.is_object(), "invalid messages terminal metadata");
    if (stop_details) {
        PAL_DECODE_REQUIRE(value.contains("type") && value.at("type") == "refusal",
                           "unknown messages stop details");
        for (auto name : {"category", "explanation"})
            PAL_DECODE_REQUIRE(!present(&value, name) || value.at(name).is_string(),
                               "invalid messages refusal details");
        draft->remember_provider_metadata("stop_details", transfer::move(value));
    } else {
        PAL_DECODE_TRY(id, required_text(&value, "id"));
        PAL_DECODE_TRY(expires, required_text(&value, "expires_at"));
        PAL_DECODE_REQUIRE(!id.empty() && !expires.empty(), "invalid messages container identity");
        draft->remember_provider_metadata("container", transfer::move(value));
    }
    return {};
}
inline DecodeResult<ObservationBatchCore> read_anthropic_block(EndpointConfig const* config,
                                                               SemanticDraftCore* draft,
                                                               ir::Json const* block,
                                                               std::size_t index, bool commit) {
    PAL_DECODE_TRY(type, required_text(block, "type"));
    ObservationBatchCore observations;
    ItemKind kind;
    std::optional<std::string> call_id;
    if (type == "text") {
        PAL_DECODE_STATUS(anthropic_text_block(block));
        PAL_DECODE_TRY(text, required_text(block, "text"));
        PAL_DECODE_TRY(observed, draft->append_result(transfer::move(text)));
        PAL_DECODE_STATUS(observations.add_result(transfer::move(observed)));
        kind = ItemKind::message;
    } else if (type == "thinking") {
        PAL_DECODE_STATUS(anthropic_thinking(config, block, false));
        PAL_DECODE_TRY(observed,
                       draft->reason_result(block->at("thinking").get<std::string>(), false));
        PAL_DECODE_STATUS(observations.add_result(transfer::move(observed)));
        kind = ItemKind::reasoning;
    } else if (type == "redacted_thinking") {
        PAL_DECODE_STATUS(anthropic_redacted(block));
        PAL_DECODE_TRY(observed, draft->reason_result("", true));
        PAL_DECODE_STATUS(observations.add_result(transfer::move(observed)));
        kind = ItemKind::reasoning;
    } else if (type == "tool_use") {
        PAL_DECODE_TRY(call, anthropic_call(config, block));
        call_id.emplace(call.call_id);
        PAL_DECODE_TRY(observed, draft->call_result(transfer::move(call)));
        PAL_DECODE_STATUS(observations.add_result(transfer::move(observed)));
        kind = ItemKind::tool_call;
    } else
        return decode_error((official_wire::AnthropicContent::match(type) ||
                             official_wire::AnthropicBetaContent::match(type))
                                ? "documented messages block is outside the admitted profile"
                                : "unknown messages response block");
    if (commit) {
        std::string id;
        if (call_id)
            id.assign(*call_id);
        else {
            PAL_DECODE_TRY(value, item_identity_result(draft, block, index));
            id.assign(transfer::move(value));
        }
        PAL_DECODE_TRY(observed,
                       draft->commit_result(transfer::move(id), kind, transfer::move(call_id)));
        PAL_DECODE_STATUS(observations.add_result(transfer::move(observed)));
    }
    return observations;
}
inline DecodeResult<ir::Finish> anthropic_finish(std::string const* value, bool has_tools) {
    if (*value == "end_turn" || *value == "stop_sequence" || *value == "tool_use")
        return *value == "tool_use" || has_tools ? ir::Finish::tool_calls : ir::Finish::stop;
    if (*value == "max_tokens")
        return ir::Finish::length;
    if (*value == "refusal")
        return ir::Finish::content_filter;
    return decode_error((official_wire::AnthropicStop::match(*value) ||
                         official_wire::AnthropicBetaStop::match(*value))
                            ? "documented messages stop is outside the admitted profile"
                            : "unknown messages finish");
}
struct AnthropicBlockMachine final : jacquard::AnthropicBlockPhase::Machine<AnthropicBlockMachine> {

    using Hooks = jacquard::overload<jacquard::no_hook, jacquard::allow_all>;
};
static_assert(AnthropicBlockMachine::validate_rulebook());

class AnthropicDecoder final {
    using Phase = AnthropicBlockMachine;
    Phase phase;
    SemanticDraftCore draft;
    ResponsesUsage usage;
    ProviderResponseEvidence evidence;
    std::int64_t provider_sequence = -1;
    bool emit_evidence = false;
    bool usage_tier_reported = false;
    ir::Json blocks = ir::Json::array();
    std::string tool_input;
    std::optional<ir::Json> abandoned_source;
    std::uint64_t unknown_activity_count = 0;
    bool refusal_details_seen = false;
    std::optional<std::string> stop_sequence, raw_stop_reason;
    template <Phase::Event E> void transition() noexcept {
        if (!phase.dispatch<E>()) {
            std::fputs("native anthropic block phase invariant\n", stderr);
            std::terminate();
        }
    }
    bool admit_reporting(std::optional<std::int64_t> sequence) noexcept {
        if (!sequence)
            return true;
        if (*sequence <= provider_sequence)
            return false;
        provider_sequence = *sequence;
        return true;
    }
    void identity_fact(std::string_view value, std::optional<std::string>* slot) {
        auto first = value.find_first_not_of(" \t\r\n\v\f");
        if (first == value.npos)
            return;
        value.remove_suffix(value.size() - value.find_last_not_of(" \t\r\n\v\f") - 1);
        value.remove_prefix(first);
        if (!*slot || **slot != value) {
            slot->emplace(std::string(value));
            emit_evidence = true;
        }
    }
    void identity_facts(ProviderIdentity const* id) {
        identity_fact(id->generation, &evidence.generation_id);
        identity_fact(id->model, &evidence.returned_model);
        identity_fact(id->provider, &evidence.actual_provider);
        if (!usage_tier_reported)
            identity_fact(id->tier, &evidence.service_tier);
    }
    DecodeStatus report(ir::Json const* counters, ir::Json const* diagnostics, bool final) {
        if (counters->is_object() && usage.observe(lease::access::make_ro(*counters), final)) {
            PAL_DECODE_TRY(snapshot, usage.exclusive_snapshot());
            evidence.usage.emplace(transfer::move(snapshot));
            emit_evidence = true;
            // Anthropic documents the effective tier under Message.usage, not
            // the response root. Prefer that actual receipt over gateway echoes,
            // and do not erase it when later partial usage omits the field.
            if (auto tier = counters->find("service_tier");
                tier != counters->end() && !tier->is_null()) {
                PAL_DECODE_REQUIRE(tier->is_string(), "invalid messages usage service tier");
                auto const* value = &tier->get_ref<std::string const&>();
                if (!blank(*value)) {
                    identity_fact(*value, &evidence.service_tier);
                    usage_tier_reported = true;
                }
            }
        }
        if (diagnostics->is_object()) {
            ir::Json safe = ir::Json::object();
            for (auto key : {"type", "reason", "comparison_response_id"})
                if (auto found = diagnostics->find(key); found != diagnostics->end())
                    wire_json::put(&safe, key, *found);
            evidence.cache_diagnostics.emplace(transfer::move(safe));
            emit_evidence = true;
        }
        return {};
    }
    DecodeStatus report_object(ir::Json const* object, bool final, bool identity) {
        if (!object->is_object())
            return {};
        if (identity) {
            auto read = [object, this](char const* key, std::optional<std::string>* slot) {
                if (auto found = object->find(key); found != object->end() && found->is_string())
                    identity_fact(found->template get_ref<std::string const&>(), slot);
            };
            read("id", &evidence.generation_id);
            read("model", &evidence.returned_model);
            read("provider", &evidence.actual_provider);
            if (!usage_tier_reported)
                read("service_tier", &evidence.service_tier);
        }
        auto counters = object->find("usage"),
             diagnostics = object->find("prompt_cache_diagnostics");
        static const ir::Json absent;
        return report(&(counters == object->end() ? absent : *counters),
                      &(diagnostics == object->end() ? absent : *diagnostics), final);
    }
    DecodeStatus report_json(ir::Json const* object) {
        if (!object->is_object())
            return {};
        std::optional<std::int64_t> sequence;
        if (auto found = object->find("sequence_number"); found != object->end()) {
            if (found->is_number_unsigned()) {
                auto n = found->get<std::uint64_t>();
                if (n <= std::uint64_t(std::numeric_limits<std::int64_t>::max()))
                    sequence.emplace(static_cast<std::int64_t>(n));
            } else if (found->is_number_integer())
                sequence.emplace(found->get<std::int64_t>());
            else if (found->is_boolean())
                sequence.emplace(found->get<bool>() ? 1 : 0);
        }
        if (!admit_reporting(sequence))
            return {};
        auto type = object->find("type");
        std::string_view name = type != object->end() && type->is_string()
                                    ? type->get_ref<std::string const&>()
                                    : std::string_view{};
        bool final = name == "message_delta" || name == "message_stop" ||
                     (name == "message" && object->contains("content")) ||
                     (name.empty() && (object->contains("content") || object->contains("output")));
        auto nested = object->find(object->contains("response") ? "response" : "message");
        if (nested != object->end())
            PAL_DECODE_STATUS(report_object(&*nested, final, true));
        return report_object(object, final,
                             object->contains("content") || object->contains("output") ||
                                 object->contains("choices") || object->contains("steps"));
    }
    DecodeStatus report_wire(anthropic_wire::Event const* wire) {
        if (!admit_reporting(wire->sequence))
            return {};
        bool final = wire->kind == anthropic_wire::Kind::message_delta ||
                     wire->kind == anthropic_wire::Kind::message_stop;
        PAL_DECODE_STATUS(
            report_object(wire->report_payload ? &wire->payload : &wire->nested, final, true));
        identity_facts(&wire->identity);
        return report(&wire->usage, &wire->diagnostics, final);
    }
    ProviderIdentity reporting_identity() const {
        return {evidence.generation_id.value_or(""), evidence.returned_model.value_or(""),
                evidence.service_tier.value_or(""), evidence.actual_provider.value_or("")};
    }
    void attach_issue(Failure* error, DecodeIssue issue) {
        // Accounting refusal must not disguise a provider rejection or its
        // submission extent. The typed counter error remains diagnostic evidence.
        error->ir_error.emplace(issue.kind);
        error->diagnostic.assign(transfer::move(issue).diagnostic);
    }
    Failure failed(Failure error) {
        return reported_failure(transfer::move(error), std::exchange(evidence, {}));
    }
    DecodeResult<ObservationBatchCore> feed_result(EndpointConfig const* config,
                                                   http::SseEvent const* event,
                                                   anthropic_wire::Event wire) {
        using enum anthropic_wire::Kind;
        PAL_DECODE_STATUS(event_identity_result(event, &wire.name));
        if (wire.kind == error) {
            PAL_DECODE_TRY(value, ir::parse_json(event->data));
            return ObservationBatchCore(failed(provider_failure(transfer::move(value))));
        }
        if (wire.kind == ping)
            return ObservationBatchCore(Activity{});
        if (wire.kind == unknown_activity) {
            draft.remember_provider_metadata("unknown_activity_count", ++unknown_activity_count);
            return ObservationBatchCore(Activity{});
        }
        if (wire.kind == message_start) {
            PAL_DECODE_REQUIRE(phase.state() == Phase::State::WaitingStart,
                               "invalid message start");
            auto const* msg = &wire.payload;
            PAL_DECODE_REQUIRE(msg->is_object() && msg->contains("role") &&
                                   msg->at("role") == "assistant" && msg->contains("content") &&
                                   msg->at("content").is_array() && msg->at("content").empty(),
                               "unsupported message start");
            PAL_DECODE_STATUS(draft.identity_result(msg));
            if (present(msg, "container"))
                PAL_DECODE_STATUS(anthropic_terminal_metadata(&draft, msg->at("container"), false));
            if (present(msg, "stop_details") || present(msg, "stop_reason") ||
                present(msg, "stop_sequence"))
                return decode_error("messages start has terminal metadata");
            transition<Phase::Event::Start>();
            return ObservationBatchCore(Activity{});
        }
        PAL_DECODE_REQUIRE(phase.state() == Phase::State::BetweenBlocks ||
                               phase.state() == Phase::State::BlockOpen,
                           "message event outside active stream");
        if (wire.kind == block_start) {
            PAL_DECODE_REQUIRE(phase.state() == Phase::State::BetweenBlocks &&
                                   !draft.finish_reason() &&
                                   std::uint64_t(wire.index) == blocks.size(),
                               "invalid block start");
            auto const* block = &wire.payload;
            PAL_DECODE_TRY(kind, required_text(block, "type"));
            ObservationBatchCore observations;
            if (kind == "text") {
                PAL_DECODE_STATUS(anthropic_text_block(block));
                PAL_DECODE_TRY(text, required_text(block, "text"));
                PAL_DECODE_TRY(observed, draft.append_result(transfer::move(text)));
                PAL_DECODE_STATUS(observations.add_result(transfer::move(observed)));
            } else if (kind == "thinking") {
                PAL_DECODE_STATUS(anthropic_thinking(config, block, true));
                PAL_DECODE_TRY(text, required_text(block, "thinking"));
                PAL_DECODE_TRY(observed, draft.reason_result(transfer::move(text), false));
                PAL_DECODE_STATUS(observations.add_result(transfer::move(observed)));
            } else if (kind == "redacted_thinking") {
                PAL_DECODE_STATUS(anthropic_redacted(block));
                PAL_DECODE_TRY(observed, draft.reason_result("", true));
                PAL_DECODE_STATUS(observations.add_result(transfer::move(observed)));
            } else if (kind == "tool_use") {
                auto parsed = anthropic_call(config, block);
                if (auto* issue = std::get_if<DecodeIssue>(&parsed))
                    return DecodeIssue{issue->kind, std::exchange(issue->diagnostic, {})};
                tool_input.clear();
            } else
                return decode_error(
                    (official_wire::AnthropicContent::match(kind) ||
                     official_wire::AnthropicBetaContent::match(kind))
                        ? "documented messages block is outside the admitted profile"
                        : "unknown messages response block");
            blocks.push_back(*block);
            transition<Phase::Event::Open>();
            return observations;
        }
        if (wire.kind == block_delta || wire.kind == block_stop) {
            PAL_DECODE_REQUIRE(phase.state() == Phase::State::BlockOpen && !blocks.empty() &&
                                   std::uint64_t(wire.index) == blocks.size() - 1,
                               "invalid block index");
            // The block is the final, private, open array item; it has been validated
            // by Open and never leaves this synchronous owner operation.
            auto* block = &blocks.back();
            auto kind = block->at("type").get<std::string>();
            if (wire.kind == block_delta) {
                auto text = std::exchange(wire.text, {});
                Observation observed = Activity{};
                if (kind == "text" && wire.delta_kind == anthropic_wire::DeltaKind::text) {
                    block->at("text").get_ref<std::string&>() += text;
                    PAL_DECODE_TRY(value, draft.append_result(transfer::move(text)));
                    transfer::install(&observed, transfer::move(value));
                } else if (kind == "text" &&
                           wire.delta_kind == anthropic_wire::DeltaKind::citation) {
                    PAL_DECODE_STATUS(anthropic_citation(&wire.citation));
                    auto* citations = &(*block)["citations"];
                    if (citations->is_null())
                        wire_json::replace(citations, ir::Json::array());
                    citations->push_back(std::exchange(wire.citation, {}));
                } else if (kind == "thinking" &&
                           wire.delta_kind == anthropic_wire::DeltaKind::thinking) {
                    block->at("thinking").get_ref<std::string&>() += text;
                    PAL_DECODE_TRY(value, draft.reason_result(transfer::move(text), false));
                    transfer::install(&observed, transfer::move(value));
                } else if (kind == "thinking" &&
                           wire.delta_kind == anthropic_wire::DeltaKind::signature) {
                    // Unlike thinking_delta, signature_delta is an opaque complete
                    // receipt (the pinned SDK assigns it, never concatenates it).
                    wire_json::put(block, "signature", transfer::move(text));
                } else if (kind == "tool_use" &&
                           wire.delta_kind == anthropic_wire::DeltaKind::input_json) {
                    PAL_DECODE_REQUIRE(block->at("input").empty(),
                                       "mixed messages tool input representations");
                    tool_input += text;
                } else
                    return decode_error("delta does not match message block");
                transition<Phase::Event::Delta>();
                return ObservationBatchCore(transfer::move(observed));
            }
            ObservationBatchCore observations;
            PAL_DECODE_TRY(id, item_identity_result(&draft, block, blocks.size() - 1));
            if (kind == "tool_use") {
                if (!tool_input.empty()) {
                    if (config->response_hooks) {
                        // The model hook may accept a provider-specific non-JSON input.
                        // Retain the original wire value; semantic reading applies the
                        // same hook both at item closure and at replay verification.
                        auto parsed = ir::parse_json(tool_input);
                        if (auto* object = std::get_if<ir::Json>(&parsed);
                            object && object->is_object())
                            wire_json::put(block, "input",
                                           std::get<ir::Json>(transfer::move(parsed)));
                        else
                            wire_json::put(block, "input", tool_input);
                    } else {
                        PAL_DECODE_TRY(args, parse_arguments_result(tool_input));
                        wire_json::put(block, "input", transfer::move(args));
                    }
                }
                PAL_DECODE_TRY(call, anthropic_call(config, block));
                auto call_id = call.call_id;
                PAL_DECODE_TRY(value, draft.call_result(transfer::move(call)));
                PAL_DECODE_STATUS(observations.add_result(transfer::move(value)));
                PAL_DECODE_TRY(committed,
                               draft.commit_result(transfer::move(id), ItemKind::tool_call,
                                                   transfer::move(call_id)));
                PAL_DECODE_STATUS(observations.add_result(transfer::move(committed)));
                tool_input.clear();
            } else if (kind == "thinking" || kind == "redacted_thinking") {
                if (kind == "thinking")
                    PAL_DECODE_STATUS(anthropic_thinking(config, block, false));
                PAL_DECODE_TRY(committed,
                               draft.commit_result(transfer::move(id), ItemKind::reasoning, {}));
                PAL_DECODE_STATUS(observations.add_result(transfer::move(committed)));
            } else {
                PAL_DECODE_TRY(committed,
                               draft.commit_result(transfer::move(id), ItemKind::message, {}));
                PAL_DECODE_STATUS(observations.add_result(transfer::move(committed)));
            }
            transition<Phase::Event::Close>();
            return observations;
        }
        if (wire.kind == message_delta) {
            if (wire.stop_reason && (*wire.stop_reason == "model_context_window_exceeded" ||
                                     *wire.stop_reason == "pause_turn")) {
                PAL_DECODE_TRY(raw, ir::parse_json(event->data));
                return ObservationBatchCore(failed(provider_failure(transfer::move(raw))));
            }
            if (phase.state() == Phase::State::BlockOpen) {
                // The official max-token fixture may end during partial tool JSON.
                // Only this explicit terminal may abandon a speculative tool draft.
                PAL_DECODE_REQUIRE(wire.stop_reason && *wire.stop_reason == "max_tokens" &&
                                       !blocks.empty() && blocks.back().at("type") == "tool_use",
                                   "message delta before block stop");
                abandoned_source.emplace(ir::Json{{"content", blocks}});
                if (!tool_input.empty())
                    wire_json::put(&(*abandoned_source)["content"].back(), "input", tool_input);
                blocks.erase(blocks.end() - 1);
                tool_input.clear();
                transition<Phase::Event::Abandon>();
            }
            PAL_DECODE_REQUIRE(phase.state() == Phase::State::BetweenBlocks,
                               "message delta before block stop");
            refusal_details_seen |= !wire.stop_details.is_null();
            if (wire.stop_sequence) {
                PAL_DECODE_REQUIRE(!stop_sequence || *wire.stop_sequence == *stop_sequence,
                                   "messages stop sequence changed");
                stop_sequence.emplace(*std::exchange(wire.stop_sequence, {}));
                draft.remember_provider_metadata("stop_sequence", *stop_sequence);
            }
            PAL_DECODE_STATUS(
                anthropic_terminal_metadata(&draft, std::exchange(wire.stop_details, {}), true));
            PAL_DECODE_STATUS(
                anthropic_terminal_metadata(&draft, std::exchange(wire.container, {}), false));
            if (wire.stop_reason) {
                PAL_DECODE_REQUIRE(!raw_stop_reason || *raw_stop_reason == *wire.stop_reason,
                                   "messages stop reason changed");
                raw_stop_reason.emplace(*wire.stop_reason);
                PAL_DECODE_REQUIRE(!refusal_details_seen || *wire.stop_reason == "refusal",
                                   "messages refusal details contradict stop reason");
                PAL_DECODE_REQUIRE(!stop_sequence || *wire.stop_reason == "stop_sequence",
                                   "messages stop sequence contradicts stop reason");
                PAL_DECODE_TRY(reason, anthropic_finish(&*wire.stop_reason, draft.has_tools()));
                PAL_DECODE_STATUS(draft.mark_result(reason));
            }
            transition<Phase::Event::Metadata>();
            return ObservationBatchCore(Activity{});
        }
        if (wire.kind == message_stop) {
            PAL_DECODE_REQUIRE(phase.state() == Phase::State::BetweenBlocks,
                               "message stop before block stop");
            transition<Phase::Event::Stop>();
            return ObservationBatchCore(finish(config));
        }
        return decode_error("unsupported message event");
    }
    DecodeResult<ir::ResponseRef> finish_result(EndpointConfig const* config) {
        PAL_DECODE_REQUIRE(phase.state() == Phase::State::Stopped, "missing message stop");
        PAL_DECODE_REQUIRE(!refusal_details_seen ||
                               (raw_stop_reason && *raw_stop_reason == "refusal"),
                           "messages refusal details contradict stop reason");
        PAL_DECODE_REQUIRE(!stop_sequence ||
                               (raw_stop_reason && *raw_stop_reason == "stop_sequence"),
                           "messages stop sequence contradicts stop reason");
        SemanticDraftCore replay(draft.message_id());
        for (std::size_t i = 0; i < blocks.size(); ++i) {
            auto result = read_anthropic_block(config, &replay, &blocks[i], i, false);
            if (auto* issue = std::get_if<DecodeIssue>(&result))
                return DecodeIssue{issue->kind, std::exchange(issue->diagnostic, {})};
        }
        PAL_DECODE_TRY(matches, replay.matches_result(&draft));
        PAL_DECODE_REQUIRE(matches, "messages replay semantics changed");
        auto accounting = evidence.usage.value_or(ir::Usage{});
        return from_ir(draft.seal_result(
            config, {{"content", std::exchange(blocks, {})}}, transfer::move(accounting),
            std::exchange(abandoned_source, {}), reporting_identity()));
    }
    DecodeResult<ir::ResponseRef> decode_result(EndpointConfig const* config, ir::Json value) {
        PAL_DECODE_REQUIRE(value.is_object() && value.contains("role") &&
                               value.at("role") == "assistant",
                           "non-assistant response");
        PAL_DECODE_REQUIRE(value.contains("content") && value.at("content").is_array(),
                           "invalid message content");
        PAL_DECODE_STATUS(draft.identity_result(&value));
        PAL_DECODE_TRY(raw, required_text(&value, "stop_reason"));
        auto content = std::exchange(value.at("content"), {});
        std::optional<ir::Json> source;
        // A non-stream truncated last tool block has no separate block-stop
        // proof. Even a parseable partial object cannot establish authority.
        if (raw == "max_tokens" && !content.empty() && content.back().is_object() &&
            content.back().contains("type") && content.back().at("type") == "tool_use") {
            PAL_DECODE_STATUS(anthropic_call_header(&content.back()));
            source.emplace(ir::Json{{"content", content}});
            content.erase(content.end() - 1);
        }
        for (std::size_t i = 0; i < content.size(); ++i) {
            auto result = read_anthropic_block(config, &draft, &content[i], i, true);
            if (auto* issue = std::get_if<DecodeIssue>(&result))
                return DecodeIssue{issue->kind, std::exchange(issue->diagnostic, {})};
        }
        if (present(&value, "stop_details"))
            PAL_DECODE_STATUS(anthropic_terminal_metadata(&draft, value.at("stop_details"), true));
        if (present(&value, "container"))
            PAL_DECODE_STATUS(anthropic_terminal_metadata(&draft, value.at("container"), false));
        PAL_DECODE_REQUIRE(!present(&value, "stop_details") || raw == "refusal",
                           "messages refusal details contradict stop reason");
        if (present(&value, "stop_sequence")) {
            PAL_DECODE_REQUIRE(value.at("stop_sequence").is_string() && raw == "stop_sequence",
                               "invalid messages stop sequence");
            draft.remember_provider_metadata("stop_sequence", value.at("stop_sequence"));
        }
        PAL_DECODE_TRY(reason, anthropic_finish(&raw, draft.has_tools()));
        PAL_DECODE_STATUS(draft.mark_result(reason));
        auto accounting = evidence.usage.value_or(ir::Usage{});
        return from_ir(draft.seal_result(config, {{"content", transfer::move(content)}},
                                         transfer::move(accounting), transfer::move(source),
                                         reporting_identity()));
    }

  public:
    explicit AnthropicDecoder(std::string id) : draft(transfer::move(id)) {}
    ObservationBatchCore feed(EndpointConfig const* config, http::SseEvent const* event) {
        emit_evidence = false;
        auto parsed = anthropic_wire::parse(event->data, ir::JsonScanMode::automatic);
        if (auto* error = std::get_if<ir::Error>(&parsed)) {
            // Only the cold malformed-event path inspects a full JSON object
            // for already-reported accounting; semantic refusal is preserved.
            auto raw = ir::parse_json(event->data);
            if (auto* object = std::get_if<ir::Json>(&raw))
                if (auto reporting = report_json(&*object))
                    return ObservationBatchCore(failed(
                        protocol_issue(reporting->kind, std::string(reporting->diagnostic))));
            return ObservationBatchCore(
                failed(protocol_issue(error->kind, std::string(error->diagnostic))));
        }
        auto wire = std::get<0>(transfer::move(parsed));
        if (wire.kind == anthropic_wire::Kind::unknown_activity) {
            auto result = feed_result(config, event, transfer::move(wire));
            if (auto* error = std::get_if<DecodeIssue>(&result))
                return ObservationBatchCore(
                    failed(protocol_issue(error->kind, std::string(error->diagnostic))));
            return std::get<0>(transfer::move(result));
        }
        if (auto error = report_wire(&wire)) {
            if (wire.kind == anthropic_wire::Kind::error) {
                auto rejected = failure(FailureKind::provider, Extent::submitted);
                attach_provider_detail(&rejected, ir::parse_json(event->data));
                attach_issue(&rejected, *transfer::move(error));
                return ObservationBatchCore(failed(transfer::move(rejected)));
            }
            return ObservationBatchCore(
                failed(protocol_issue(error->kind, std::string(error->diagnostic))));
        }
        auto result = feed_result(config, event, transfer::move(wire));
        if (auto* error = std::get_if<DecodeIssue>(&result))
            return ObservationBatchCore(
                failed(protocol_issue(error->kind, std::string(error->diagnostic))));
        auto batch = std::get<0>(transfer::move(result));
        if (emit_evidence && !evidence.empty() && !semantic_terminal(&batch.first))
            batch.prepend_evidence(evidence);
        return batch;
    }
    Observation finish(EndpointConfig const* config) {
        auto result = finish_result(config);
        return response_observation(transfer::move(result), ReplayProof::exact,
                                    std::exchange(evidence, {}));
    }
    static Observation decode_keepalive(ir::Json value) {
        AnthropicDecoder decoder("keepalive");
        auto reporting = decoder.report_json(&value);
        if (!value.is_object())
            return decoder.failed(invalid_shape_response("invalid Anthropic keepalive response"));
        auto type = value.find("type"), status = value.find("status");
        if (present(&value, "error") || (type != value.end() && *type == "error") ||
            (status != value.end() && (*status == "failed" || *status == "cancelled"))) {
            auto rejected = failure(FailureKind::provider, Extent::submitted);
            if (reporting)
                decoder.attach_issue(&rejected, *transfer::move(reporting));
            wire_json::replace(&rejected.provider_detail, transfer::move(value));
            return decoder.failed(transfer::move(rejected));
        }
        if (reporting)
            return decoder.failed(
                protocol_issue(reporting->kind, std::string(reporting->diagnostic)));
        return KeepaliveCompleted{std::exchange(decoder.evidence, {})};
    }
    static Observation decode(EndpointConfig const* config, ir::Json value, std::string id) {
        AnthropicDecoder decoder(transfer::move(id));
        auto reporting = decoder.report_json(&value);
        if (present(&value, "error") || (present(&value, "type") && value.at("type") == "error") ||
            (present(&value, "stop_reason") &&
             (value.at("stop_reason") == "model_context_window_exceeded" ||
              value.at("stop_reason") == "pause_turn"))) {
            auto rejected = failure(FailureKind::provider, Extent::submitted);
            if (reporting)
                decoder.attach_issue(&rejected, *transfer::move(reporting));
            wire_json::replace(&rejected.provider_detail, transfer::move(value));
            return decoder.failed(transfer::move(rejected));
        }
        if (reporting)
            return decoder.failed(
                protocol_issue(reporting->kind, std::string(reporting->diagnostic)));
        auto result = decoder.decode_result(config, transfer::move(value));
        return response_observation(transfer::move(result), ReplayProof::exact,
                                    std::exchange(decoder.evidence, {}));
    }
};
}
