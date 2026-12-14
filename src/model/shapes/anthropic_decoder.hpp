#pragma once
#include "codec_values.hpp"
#include "anthropic_event_parser.hpp"
#include "responses_usage.hpp"
#define SM_DEF "anthropic_block_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::model::shapes {
#define ANTHROPIC_REQUIRE(condition, diagnostic)                                                   \
    do {                                                                                           \
        if (!(condition))                                                                          \
            return semantic_error(diagnostic);                                                     \
    } while (false)
#define ANTHROPIC_STATUS(expression)                                                               \
    do {                                                                                           \
        if (auto error = (expression))                                                             \
            return *error;                                                                         \
    } while (false)
#define ANTHROPIC_TRY(name, expression)                                                            \
    auto name##_result = (expression);                                                             \
    if (auto* error = std::get_if<ir::Error>(&name##_result))                                      \
        return *error;                                                                             \
    auto name = std::move(std::get<0>(name##_result))

inline ir::Status anthropic_call_header(ir::Json const& block) {
    ANTHROPIC_STATUS(
        require_fields_result(block, {"type", "id", "name", "input", "caller", "toolset_name"}));
    if (present(block, "caller")) {
        auto const& caller = block.at("caller");
        ANTHROPIC_STATUS(require_fields_result(caller, {"type"}));
        ANTHROPIC_REQUIRE(caller.contains("type") && caller.at("type") == "direct",
                          "messages tool caller has no direct client authority");
    }
    ANTHROPIC_REQUIRE(!present(block, "toolset_name") ||
                          (block.at("toolset_name").is_string() &&
                           block.at("toolset_name").get_ref<std::string const&>().empty()),
                      "messages toolset is not bound to the client tool surface");
    ANTHROPIC_REQUIRE(block.contains("type") && block.at("type") == "tool_use" &&
                          block.contains("input"),
                      "invalid tool block");
    ANTHROPIC_TRY(id, required_text(block, "id"));
    ANTHROPIC_TRY(name, required_text(block, "name"));
    ANTHROPIC_REQUIRE(!blank(id) && !blank(name), "invalid tool block identity");
    return {};
}
inline ir::Result<ir::ToolCall> anthropic_call(EndpointConfig const& config,
                                               ir::Json const& block) {
    ANTHROPIC_STATUS(anthropic_call_header(block));
    ANTHROPIC_TRY(id, required_text(block, "id"));
    ANTHROPIC_TRY(name, required_text(block, "name"));
    auto input = block.at("input");
    if (config.response_hooks) {
        ANTHROPIC_TRY(normalized,
                      (*config.response_hooks)->normalize_tool_input(name, std::move(input)));
        input = std::move(normalized);
    }
    return typed_call_result(std::move(id), std::move(name), std::move(input));
}
inline ir::Status anthropic_thinking(EndpointConfig const& config, ir::Json const& block,
                                     bool open = false) {
    ANTHROPIC_STATUS(require_fields_result(block, {"type", "thinking", "signature"}));
    ANTHROPIC_REQUIRE(block.contains("thinking") && block.at("thinking").is_string(),
                      "invalid thinking text");
    ANTHROPIC_REQUIRE(!present(block, "signature") || block.at("signature").is_string(),
                      "invalid thinking signature");
    ANTHROPIC_REQUIRE(
        open ||
            (config.response_hooks && !(*config.response_hooks)->requires_reasoning_signature()) ||
            (present(block, "signature") &&
             !blank(block.at("signature").get_ref<std::string const&>())),
        "thinking block has no provider signature");
    return {};
}
inline ir::Status anthropic_redacted(ir::Json const& block) {
    ANTHROPIC_STATUS(require_fields_result(block, {"type", "data"}));
    ANTHROPIC_TRY(data, required_text(block, "data"));
    ANTHROPIC_REQUIRE(!blank(data), "empty redacted thinking");
    return {};
}
inline ir::Status anthropic_citation(ir::Json const& citation) {
    ANTHROPIC_TRY(type, required_text(citation, "type"));
    ANTHROPIC_REQUIRE(official_wire::AnthropicCitation::match(type),
                      "unknown messages citation type");
    return {};
}
inline ir::Status anthropic_text_block(ir::Json const& block) {
    ANTHROPIC_STATUS(require_fields_result(block, {"type", "text", "citations"}));
    if (present(block, "citations")) {
        ANTHROPIC_REQUIRE(block.at("citations").is_array(), "invalid messages citations");
        for (auto const& citation : block.at("citations"))
            ANTHROPIC_STATUS(anthropic_citation(citation));
    }
    return {};
}
inline ir::Status anthropic_terminal_metadata(SemanticDraftCore& draft, ir::Json value,
                                              bool stop_details) {
    if (value.is_null())
        return {};
    ANTHROPIC_REQUIRE(value.is_object(), "invalid messages terminal metadata");
    if (stop_details) {
        ANTHROPIC_REQUIRE(value.contains("type") && value.at("type") == "refusal",
                          "unknown messages stop details");
        for (auto name : {"category", "explanation"})
            ANTHROPIC_REQUIRE(!present(value, name) || value.at(name).is_string(),
                              "invalid messages refusal details");
        draft.remember_provider_metadata("stop_details", std::move(value));
    } else {
        ANTHROPIC_TRY(id, required_text(value, "id"));
        ANTHROPIC_TRY(expires, required_text(value, "expires_at"));
        ANTHROPIC_REQUIRE(!id.empty() && !expires.empty(), "invalid messages container identity");
        draft.remember_provider_metadata("container", std::move(value));
    }
    return {};
}
inline ir::Result<ObservationBatchCore>
read_anthropic_block(EndpointConfig const& config, SemanticDraftCore& draft, ir::Json const& block,
                     std::size_t index, bool commit = true) {
    ANTHROPIC_TRY(type, required_text(block, "type"));
    ObservationBatchCore observations;
    ItemKind kind;
    std::optional<std::string> call_id;
    if (type == "text") {
        ANTHROPIC_STATUS(anthropic_text_block(block));
        ANTHROPIC_TRY(text, required_text(block, "text"));
        ANTHROPIC_TRY(observed, draft.append_result(std::move(text)));
        ANTHROPIC_STATUS(observations.add_result(std::move(observed)));
        kind = ItemKind::message;
    } else if (type == "thinking") {
        ANTHROPIC_STATUS(anthropic_thinking(config, block));
        ANTHROPIC_TRY(observed, draft.reason_result(block.at("thinking").get<std::string>()));
        ANTHROPIC_STATUS(observations.add_result(std::move(observed)));
        kind = ItemKind::reasoning;
    } else if (type == "redacted_thinking") {
        ANTHROPIC_STATUS(anthropic_redacted(block));
        ANTHROPIC_TRY(observed, draft.reason_result("", true));
        ANTHROPIC_STATUS(observations.add_result(std::move(observed)));
        kind = ItemKind::reasoning;
    } else if (type == "tool_use") {
        ANTHROPIC_TRY(call, anthropic_call(config, block));
        call_id = call.call_id;
        ANTHROPIC_TRY(observed, draft.call_result(std::move(call)));
        ANTHROPIC_STATUS(observations.add_result(std::move(observed)));
        kind = ItemKind::tool_call;
    } else
        return semantic_error((official_wire::AnthropicContent::match(type) ||
                               official_wire::AnthropicBetaContent::match(type))
                                  ? "documented messages block is outside the admitted profile"
                                  : "unknown messages response block");
    if (commit) {
        std::string id;
        if (call_id)
            id = *call_id;
        else {
            ANTHROPIC_TRY(value, item_identity_result(draft, block, index));
            id = std::move(value);
        }
        ANTHROPIC_TRY(observed, draft.commit_result(std::move(id), kind, std::move(call_id)));
        ANTHROPIC_STATUS(observations.add_result(std::move(observed)));
    }
    return observations;
}
inline ir::Result<ir::Finish> anthropic_finish(std::string const& value, bool has_tools) {
    if (value == "end_turn" || value == "stop_sequence" || value == "tool_use")
        return value == "tool_use" || has_tools ? ir::Finish::tool_calls : ir::Finish::stop;
    if (value == "max_tokens")
        return ir::Finish::length;
    if (value == "refusal")
        return ir::Finish::content_filter;
    return semantic_error((official_wire::AnthropicStop::match(value) ||
                           official_wire::AnthropicBetaStop::match(value))
                              ? "documented messages stop is outside the admitted profile"
                              : "unknown messages finish");
}
struct AnthropicBlockMachine final : jacquard::AnthropicBlockPhase::Machine<AnthropicBlockMachine> {
    struct Rules {
        template <State F, Event E, State T>
        constexpr bool operator()(trans_t<F, E, T>, AnthropicBlockMachine&) const noexcept {
            return true;
        }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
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
    void identity_fact(std::string_view value, std::optional<std::string>& slot) {
        auto first = value.find_first_not_of(" \t\r\n\v\f");
        if (first == value.npos)
            return;
        value = value.substr(first, value.find_last_not_of(" \t\r\n\v\f") - first + 1);
        if (!slot || *slot != value) {
            slot = std::string(value);
            emit_evidence = true;
        }
    }
    void identity_facts(ProviderIdentity const& id) {
        identity_fact(id.generation, evidence.generation_id);
        identity_fact(id.model, evidence.returned_model);
        identity_fact(id.provider, evidence.actual_provider);
        if (!usage_tier_reported)
            identity_fact(id.tier, evidence.service_tier);
    }
    ir::Status report(ir::Json const& counters, ir::Json const& diagnostics, bool final) {
        if (counters.is_object() && usage.observe(lease::access::make_ro(counters), final)) {
            ANTHROPIC_TRY(snapshot, usage.exclusive_snapshot());
            evidence.usage = std::move(snapshot);
            emit_evidence = true;
            // Anthropic documents the effective tier under Message.usage, not
            // the response root. Prefer that actual receipt over gateway echoes,
            // and do not erase it when later partial usage omits the field.
            if (auto tier = counters.find("service_tier");
                tier != counters.end() && !tier->is_null()) {
                ANTHROPIC_REQUIRE(tier->is_string(), "invalid messages usage service tier");
                auto const& value = tier->get_ref<std::string const&>();
                if (!blank(value)) {
                    identity_fact(value, evidence.service_tier);
                    usage_tier_reported = true;
                }
            }
        }
        if (diagnostics.is_object()) {
            ir::Json safe = ir::Json::object();
            for (auto key : {"type", "reason", "comparison_response_id"})
                if (auto found = diagnostics.find(key); found != diagnostics.end())
                    safe[key] = *found;
            evidence.cache_diagnostics = std::move(safe);
            emit_evidence = true;
        }
        return {};
    }
    ir::Status report_object(ir::Json const& object, bool final, bool identity) {
        if (!object.is_object())
            return {};
        if (identity) {
            auto read = [&](char const* key, auto& slot) {
                if (auto found = object.find(key); found != object.end() && found->is_string())
                    identity_fact(found->template get_ref<std::string const&>(), slot);
            };
            read("id", evidence.generation_id);
            read("model", evidence.returned_model);
            read("provider", evidence.actual_provider);
            if (!usage_tier_reported)
                read("service_tier", evidence.service_tier);
        }
        auto counters = object.find("usage"), diagnostics = object.find("prompt_cache_diagnostics");
        static const ir::Json absent;
        return report(counters == object.end() ? absent : *counters,
                      diagnostics == object.end() ? absent : *diagnostics, final);
    }
    ir::Status report_json(ir::Json const& object) {
        if (!object.is_object())
            return {};
        std::optional<std::int64_t> sequence;
        if (auto found = object.find("sequence_number"); found != object.end()) {
            if (found->is_number_unsigned()) {
                auto n = found->get<std::uint64_t>();
                if (n <= std::uint64_t(std::numeric_limits<std::int64_t>::max()))
                    sequence = static_cast<std::int64_t>(n);
            } else if (found->is_number_integer())
                sequence = found->get<std::int64_t>();
            else if (found->is_boolean())
                sequence = found->get<bool>() ? 1 : 0;
        }
        if (!admit_reporting(sequence))
            return {};
        auto type = object.find("type");
        std::string_view name = type != object.end() && type->is_string()
                                    ? type->get_ref<std::string const&>()
                                    : std::string_view{};
        bool final = name == "message_delta" || name == "message_stop" ||
                     (name == "message" && object.contains("content")) ||
                     (name.empty() && (object.contains("content") || object.contains("output")));
        auto nested = object.find("response");
        if (nested == object.end())
            nested = object.find("message");
        if (nested != object.end())
            ANTHROPIC_STATUS(report_object(*nested, final, true));
        return report_object(object, final,
                             object.contains("content") || object.contains("output") ||
                                 object.contains("choices") || object.contains("steps"));
    }
    ir::Status report_wire(anthropic_wire::Event const& wire) {
        if (!admit_reporting(wire.sequence))
            return {};
        bool final = wire.kind == anthropic_wire::Kind::message_delta ||
                     wire.kind == anthropic_wire::Kind::message_stop;
        ANTHROPIC_STATUS(
            report_object(wire.report_payload ? wire.payload : wire.nested, final, true));
        identity_facts(wire.identity);
        return report(wire.usage, wire.diagnostics, final);
    }
    ProviderIdentity reporting_identity() const {
        return {evidence.generation_id.value_or(""), evidence.returned_model.value_or(""),
                evidence.service_tier.value_or(""), evidence.actual_provider.value_or("")};
    }
    Failure failed(Failure error, ir::Status reporting = {}) {
        if (reporting) {
            // Accounting refusal must not disguise a provider rejection or its
            // submission extent. The typed counter error remains diagnostic evidence.
            error.diagnostic = std::string(reporting->diagnostic);
            error.ir_error = reporting->kind;
        }
        error.evidence = std::move(evidence);
        return error;
    }
    ir::Result<ObservationBatchCore> feed_result(EndpointConfig const& config,
                                                 http::SseEvent const& event,
                                                 anthropic_wire::Event wire) {
        using enum anthropic_wire::Kind;
        ANTHROPIC_STATUS(event_identity_result(event, wire.name));
        if (wire.kind == error) {
            ANTHROPIC_TRY(value, ir::parse_json(event.data));
            return ObservationBatchCore(failed(provider_failure(std::move(value))));
        }
        if (wire.kind == ping)
            return ObservationBatchCore(Activity{});
        if (wire.kind == unknown_activity) {
            draft.remember_provider_metadata("unknown_activity_count", ++unknown_activity_count);
            return ObservationBatchCore(Activity{});
        }
        if (wire.kind == message_start) {
            ANTHROPIC_REQUIRE(phase.state() == Phase::State::WaitingStart, "invalid message start");
            auto const& msg = wire.payload;
            ANTHROPIC_REQUIRE(msg.is_object() && msg.contains("role") &&
                                  msg.at("role") == "assistant" && msg.contains("content") &&
                                  msg.at("content").is_array() && msg.at("content").empty(),
                              "unsupported message start");
            ANTHROPIC_STATUS(draft.identity_result(msg));
            if (present(msg, "container"))
                ANTHROPIC_STATUS(anthropic_terminal_metadata(draft, msg.at("container"), false));
            if (present(msg, "stop_details") || present(msg, "stop_reason") ||
                present(msg, "stop_sequence"))
                return semantic_error("messages start has terminal metadata");
            transition<Phase::Event::Start>();
            return ObservationBatchCore(Activity{});
        }
        ANTHROPIC_REQUIRE(phase.state() == Phase::State::BetweenBlocks ||
                              phase.state() == Phase::State::BlockOpen,
                          "message event outside active stream");
        if (wire.kind == block_start) {
            ANTHROPIC_REQUIRE(phase.state() == Phase::State::BetweenBlocks &&
                                  !draft.finish_reason() &&
                                  std::uint64_t(wire.index) == blocks.size(),
                              "invalid block start");
            auto const& block = wire.payload;
            ANTHROPIC_TRY(kind, required_text(block, "type"));
            ObservationBatchCore observations;
            if (kind == "text") {
                ANTHROPIC_STATUS(anthropic_text_block(block));
                ANTHROPIC_TRY(text, required_text(block, "text"));
                ANTHROPIC_TRY(observed, draft.append_result(std::move(text)));
                ANTHROPIC_STATUS(observations.add_result(std::move(observed)));
            } else if (kind == "thinking") {
                ANTHROPIC_STATUS(anthropic_thinking(config, block, true));
                ANTHROPIC_TRY(text, required_text(block, "thinking"));
                ANTHROPIC_TRY(observed, draft.reason_result(std::move(text)));
                ANTHROPIC_STATUS(observations.add_result(std::move(observed)));
            } else if (kind == "redacted_thinking") {
                ANTHROPIC_STATUS(anthropic_redacted(block));
                ANTHROPIC_TRY(observed, draft.reason_result("", true));
                ANTHROPIC_STATUS(observations.add_result(std::move(observed)));
            } else if (kind == "tool_use") {
                auto parsed = anthropic_call(config, block);
                if (auto* error = std::get_if<ir::Error>(&parsed))
                    return *error;
                tool_input.clear();
            } else
                return semantic_error(
                    (official_wire::AnthropicContent::match(kind) ||
                     official_wire::AnthropicBetaContent::match(kind))
                        ? "documented messages block is outside the admitted profile"
                        : "unknown messages response block");
            blocks.push_back(block);
            transition<Phase::Event::Open>();
            return observations;
        }
        if (wire.kind == block_delta || wire.kind == block_stop) {
            ANTHROPIC_REQUIRE(phase.state() == Phase::State::BlockOpen && !blocks.empty() &&
                                  std::uint64_t(wire.index) == blocks.size() - 1,
                              "invalid block index");
            // The block is the final, private, open array item; it has been validated
            // by Open and never leaves this synchronous owner operation.
            auto& block = blocks.back();
            auto kind = block.at("type").get<std::string>();
            if (wire.kind == block_delta) {
                auto text = std::move(wire.text);
                Observation observed = Activity{};
                if (kind == "text" && wire.delta_kind == anthropic_wire::DeltaKind::text) {
                    block.at("text").get_ref<std::string&>() += text;
                    ANTHROPIC_TRY(value, draft.append_result(std::move(text)));
                    observed = std::move(value);
                } else if (kind == "text" &&
                           wire.delta_kind == anthropic_wire::DeltaKind::citation) {
                    ANTHROPIC_STATUS(anthropic_citation(wire.citation));
                    auto& citations = block["citations"];
                    if (citations.is_null())
                        citations = ir::Json::array();
                    citations.push_back(std::move(wire.citation));
                } else if (kind == "thinking" &&
                           wire.delta_kind == anthropic_wire::DeltaKind::thinking) {
                    block.at("thinking").get_ref<std::string&>() += text;
                    ANTHROPIC_TRY(value, draft.reason_result(std::move(text)));
                    observed = std::move(value);
                } else if (kind == "thinking" &&
                           wire.delta_kind == anthropic_wire::DeltaKind::signature) {
                    // Unlike thinking_delta, signature_delta is an opaque complete
                    // receipt (the pinned SDK assigns it, never concatenates it).
                    block["signature"] = std::move(text);
                } else if (kind == "tool_use" &&
                           wire.delta_kind == anthropic_wire::DeltaKind::input_json) {
                    ANTHROPIC_REQUIRE(block.at("input").empty(),
                                      "mixed messages tool input representations");
                    tool_input += text;
                } else
                    return semantic_error("delta does not match message block");
                transition<Phase::Event::Delta>();
                return ObservationBatchCore(std::move(observed));
            }
            ObservationBatchCore observations;
            ANTHROPIC_TRY(id, item_identity_result(draft, block, blocks.size() - 1));
            if (kind == "tool_use") {
                if (!tool_input.empty()) {
                    if (config.response_hooks) {
                        // The model hook may accept a provider-specific non-JSON input.
                        // Retain the original wire value; semantic reading applies the
                        // same hook both at item closure and at replay verification.
                        auto parsed = ir::parse_json(tool_input);
                        if (auto* object = std::get_if<ir::Json>(&parsed);
                            object && object->is_object())
                            block["input"] = std::move(*object);
                        else
                            block["input"] = tool_input;
                    } else {
                        ANTHROPIC_TRY(args, parse_arguments_result(tool_input));
                        block["input"] = std::move(args);
                    }
                }
                ANTHROPIC_TRY(call, anthropic_call(config, block));
                auto call_id = call.call_id;
                ANTHROPIC_TRY(value, draft.call_result(std::move(call)));
                ANTHROPIC_STATUS(observations.add_result(std::move(value)));
                ANTHROPIC_TRY(committed, draft.commit_result(std::move(id), ItemKind::tool_call,
                                                             std::move(call_id)));
                ANTHROPIC_STATUS(observations.add_result(std::move(committed)));
                tool_input.clear();
            } else if (kind == "thinking" || kind == "redacted_thinking") {
                if (kind == "thinking")
                    ANTHROPIC_STATUS(anthropic_thinking(config, block));
                ANTHROPIC_TRY(committed, draft.commit_result(std::move(id), ItemKind::reasoning));
                ANTHROPIC_STATUS(observations.add_result(std::move(committed)));
            } else {
                ANTHROPIC_TRY(committed, draft.commit_result(std::move(id), ItemKind::message));
                ANTHROPIC_STATUS(observations.add_result(std::move(committed)));
            }
            transition<Phase::Event::Close>();
            return observations;
        }
        if (wire.kind == message_delta) {
            if (wire.stop_reason && (*wire.stop_reason == "model_context_window_exceeded" ||
                                     *wire.stop_reason == "pause_turn")) {
                ANTHROPIC_TRY(raw, ir::parse_json(event.data));
                return ObservationBatchCore(failed(provider_failure(std::move(raw))));
            }
            if (phase.state() == Phase::State::BlockOpen) {
                // The official max-token fixture may end during partial tool JSON.
                // Only this explicit terminal may abandon a speculative tool draft.
                ANTHROPIC_REQUIRE(wire.stop_reason && *wire.stop_reason == "max_tokens" &&
                                      !blocks.empty() && blocks.back().at("type") == "tool_use",
                                  "message delta before block stop");
                abandoned_source = ir::Json{{"content", blocks}};
                if (!tool_input.empty())
                    (*abandoned_source)["content"].back()["input"] = tool_input;
                blocks.erase(blocks.end() - 1);
                tool_input.clear();
                transition<Phase::Event::Abandon>();
            }
            ANTHROPIC_REQUIRE(phase.state() == Phase::State::BetweenBlocks,
                              "message delta before block stop");
            refusal_details_seen |= !wire.stop_details.is_null();
            if (wire.stop_sequence) {
                ANTHROPIC_REQUIRE(!stop_sequence || *wire.stop_sequence == *stop_sequence,
                                  "messages stop sequence changed");
                stop_sequence = std::move(wire.stop_sequence);
                draft.remember_provider_metadata("stop_sequence", *stop_sequence);
            }
            ANTHROPIC_STATUS(
                anthropic_terminal_metadata(draft, std::move(wire.stop_details), true));
            ANTHROPIC_STATUS(anthropic_terminal_metadata(draft, std::move(wire.container), false));
            if (wire.stop_reason) {
                ANTHROPIC_REQUIRE(!raw_stop_reason || *raw_stop_reason == *wire.stop_reason,
                                  "messages stop reason changed");
                raw_stop_reason = *wire.stop_reason;
                ANTHROPIC_REQUIRE(!refusal_details_seen || *wire.stop_reason == "refusal",
                                  "messages refusal details contradict stop reason");
                ANTHROPIC_REQUIRE(!stop_sequence || *wire.stop_reason == "stop_sequence",
                                  "messages stop sequence contradicts stop reason");
                ANTHROPIC_TRY(reason, anthropic_finish(*wire.stop_reason, draft.has_tools()));
                ANTHROPIC_STATUS(draft.mark_result(reason));
            }
            transition<Phase::Event::Metadata>();
            return ObservationBatchCore(Activity{});
        }
        if (wire.kind == message_stop) {
            ANTHROPIC_REQUIRE(phase.state() == Phase::State::BetweenBlocks,
                              "message stop before block stop");
            transition<Phase::Event::Stop>();
            return ObservationBatchCore(std::move(*this).finish(config));
        }
        return semantic_error("unsupported message event");
    }
    ir::Result<ir::ResponseRef> finish_result(EndpointConfig const& config) && {
        ANTHROPIC_REQUIRE(phase.state() == Phase::State::Stopped, "missing message stop");
        ANTHROPIC_REQUIRE(!refusal_details_seen ||
                              (raw_stop_reason && *raw_stop_reason == "refusal"),
                          "messages refusal details contradict stop reason");
        ANTHROPIC_REQUIRE(!stop_sequence ||
                              (raw_stop_reason && *raw_stop_reason == "stop_sequence"),
                          "messages stop sequence contradicts stop reason");
        SemanticDraftCore replay(draft.message_id());
        for (std::size_t i = 0; i < blocks.size(); ++i) {
            auto result = read_anthropic_block(config, replay, blocks[i], i, false);
            if (auto* error = std::get_if<ir::Error>(&result))
                return *error;
        }
        ANTHROPIC_TRY(matches, replay.matches_result(draft));
        ANTHROPIC_REQUIRE(matches, "messages replay semantics changed");
        auto accounting = evidence.usage.value_or(ir::Usage{});
        return std::move(draft).seal_result(config, {{"content", std::move(blocks)}},
                                            std::move(accounting), std::move(abandoned_source),
                                            reporting_identity());
    }
    ir::Result<ir::ResponseRef> decode_result(EndpointConfig const& config, ir::Json value) {
        ANTHROPIC_REQUIRE(value.is_object() && value.contains("role") &&
                              value.at("role") == "assistant",
                          "non-assistant response");
        ANTHROPIC_REQUIRE(value.contains("content") && value.at("content").is_array(),
                          "invalid message content");
        ANTHROPIC_STATUS(draft.identity_result(value));
        ANTHROPIC_TRY(raw, required_text(value, "stop_reason"));
        auto content = std::move(value.at("content"));
        std::optional<ir::Json> source;
        // A non-stream truncated last tool block has no separate block-stop
        // proof. Even a parseable partial object cannot establish authority.
        if (raw == "max_tokens" && !content.empty() && content.back().is_object() &&
            content.back().contains("type") && content.back().at("type") == "tool_use") {
            ANTHROPIC_STATUS(anthropic_call_header(content.back()));
            source = ir::Json{{"content", content}};
            content.erase(content.end() - 1);
        }
        for (std::size_t i = 0; i < content.size(); ++i) {
            auto result = read_anthropic_block(config, draft, content[i], i);
            if (auto* error = std::get_if<ir::Error>(&result))
                return *error;
        }
        if (present(value, "stop_details"))
            ANTHROPIC_STATUS(anthropic_terminal_metadata(draft, value.at("stop_details"), true));
        if (present(value, "container"))
            ANTHROPIC_STATUS(anthropic_terminal_metadata(draft, value.at("container"), false));
        ANTHROPIC_REQUIRE(!present(value, "stop_details") || raw == "refusal",
                          "messages refusal details contradict stop reason");
        if (present(value, "stop_sequence")) {
            ANTHROPIC_REQUIRE(value.at("stop_sequence").is_string() && raw == "stop_sequence",
                              "invalid messages stop sequence");
            draft.remember_provider_metadata("stop_sequence", value.at("stop_sequence"));
        }
        ANTHROPIC_TRY(reason, anthropic_finish(raw, draft.has_tools()));
        ANTHROPIC_STATUS(draft.mark_result(reason));
        auto accounting = evidence.usage.value_or(ir::Usage{});
        return std::move(draft).seal_result(config, {{"content", std::move(content)}},
                                            std::move(accounting), std::move(source),
                                            reporting_identity());
    }

  public:
    explicit AnthropicDecoder(std::string id) : draft(std::move(id)) {}
    ObservationBatchCore feed(EndpointConfig const& config, http::SseEvent const& event) {
        emit_evidence = false;
        auto parsed = anthropic_wire::parse(event.data);
        if (auto* error = std::get_if<ir::Error>(&parsed)) {
            // Only the cold malformed-event path inspects a full JSON object
            // for already-reported accounting; semantic refusal is preserved.
            auto raw = ir::parse_json(event.data);
            if (auto* object = std::get_if<ir::Json>(&raw))
                if (auto reporting = report_json(*object))
                    return failed(ir_protocol_failure(*reporting));
            return failed(ir_protocol_failure(*error));
        }
        auto wire = std::move(std::get<0>(parsed));
        if (wire.kind == anthropic_wire::Kind::unknown_activity) {
            auto result = feed_result(config, event, std::move(wire));
            if (auto* error = std::get_if<ir::Error>(&result))
                return failed(ir_protocol_failure(*error));
            return std::move(std::get<0>(result));
        }
        if (auto error = report_wire(wire)) {
            if (wire.kind == anthropic_wire::Kind::error) {
                auto rejected = failure(FailureKind::provider, Extent::submitted);
                attach_provider_detail(rejected, ir::parse_json(event.data));
                return failed(std::move(rejected), error);
            }
            return failed(ir_protocol_failure(*error));
        }
        auto result = feed_result(config, event, std::move(wire));
        if (auto* error = std::get_if<ir::Error>(&result))
            return failed(ir_protocol_failure(*error));
        auto batch = std::move(std::get<0>(result));
        if (emit_evidence && !evidence.empty() && !semantic_terminal(batch.first)) {
            if (!std::holds_alternative<Activity>(batch.first))
                batch.tail.insert(batch.tail.begin(), std::move(batch.first));
            batch.first = Activity{{}, {}, evidence};
        }
        return batch;
    }
    Observation finish(EndpointConfig const& config) && {
        auto result = std::move(*this).finish_result(config);
        return response_observation(std::move(result), ReplayProof::exact, std::move(evidence));
    }
    static Observation decode_keepalive(ir::Json value) {
        AnthropicDecoder decoder("keepalive");
        auto reporting = decoder.report_json(value);
        if (!value.is_object())
            return decoder.failed(invalid_shape_response("invalid Anthropic keepalive response"),
                                  reporting);
        auto type = value.find("type"), status = value.find("status");
        if (present(value, "error") || (type != value.end() && *type == "error") ||
            (status != value.end() && (*status == "failed" || *status == "cancelled")))
            return decoder.failed(provider_failure(std::move(value)), reporting);
        if (reporting)
            return decoder.failed(ir_protocol_failure(*reporting));
        return KeepaliveCompleted{std::move(decoder.evidence)};
    }
    static Observation decode(EndpointConfig const& config, ir::Json value, std::string id) {
        AnthropicDecoder decoder(std::move(id));
        auto reporting = decoder.report_json(value);
        if (present(value, "error") || (present(value, "type") && value.at("type") == "error") ||
            (present(value, "stop_reason") &&
             (value.at("stop_reason") == "model_context_window_exceeded" ||
              value.at("stop_reason") == "pause_turn")))
            return decoder.failed(provider_failure(std::move(value)), reporting);
        if (reporting)
            return decoder.failed(ir_protocol_failure(*reporting));
        auto result = decoder.decode_result(config, std::move(value));
        return response_observation(std::move(result), ReplayProof::exact,
                                    std::move(decoder.evidence));
    }
};
#undef ANTHROPIC_REQUIRE
#undef ANTHROPIC_STATUS
#undef ANTHROPIC_TRY
}
