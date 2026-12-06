#pragma once
#include "codec_values.hpp"
#include "completion_event_parser.hpp"
#include "responses_usage.hpp"
#include <map>

// All inputs are untrusted wire values. Propagate typed failures before
// accessing fields or mutating a published response. Local JSON/part borrows
// below never survive an owner turn or escape the decoder.
namespace pal::native_v1::model::shapes {
#define COMPLETION_REQUIRE(condition, diagnostic)                                                  \
    do {                                                                                           \
        if (!(condition))                                                                          \
            return semantic_error(diagnostic);                                                     \
    } while (false)
#define COMPLETION_STATUS(expression)                                                              \
    do {                                                                                           \
        if (auto error = (expression))                                                             \
            return *error;                                                                         \
    } while (false)
#define COMPLETION_TRY(name, expression)                                                           \
    auto name##_result = (expression);                                                             \
    if (auto* error = std::get_if<ir::Error>(&name##_result))                                      \
        return *error;                                                                             \
    auto name = std::move(std::get<0>(name##_result))
#define COMPLETION_DISCARD(expression)                                                             \
    do {                                                                                           \
        auto result = (expression);                                                                \
        if (auto* error = std::get_if<ir::Error>(&result))                                         \
            return *error;                                                                         \
    } while (false)

inline ir::Result<ir::ToolCall> completion_call(ir::Json const& value) {
    COMPLETION_STATUS(require_fields_result(value, {"id", "type", "function"}));
    COMPLETION_REQUIRE(!present(value, "type") || value.at("type") == "function",
                       "unsupported completion tool type");
    COMPLETION_REQUIRE(value.contains("function"), "missing completion tool function");
    auto const& fn = value.at("function");
    COMPLETION_STATUS(require_fields_result(fn, {"name", "arguments"}));
    COMPLETION_TRY(id, required_text(value, "id"));
    COMPLETION_TRY(name, required_text(fn, "name"));
    ir::Json args = ir::Json::object();
    if (present(fn, "arguments")) {
        COMPLETION_TRY(decoded, decode_arguments_result(fn.at("arguments")));
        args = std::move(decoded);
    }
    return typed_call_result(std::move(id), std::move(name), std::move(args));
}
inline ir::Status read_completion_message(SemanticDraftCore& draft, ir::Json const& message) {
    COMPLETION_STATUS(require_fields_result(
        message, {"role", "content", "reasoning_content", "tool_calls", "refusal", "annotations"}));
    COMPLETION_REQUIRE(!present(message, "annotations") || message.at("annotations").is_array(),
                       "invalid completion annotations");
    COMPLETION_REQUIRE(message.contains("role") && message.at("role") == "assistant",
                       "non-assistant completion response");
    if (present(message, "reasoning_content")) {
        COMPLETION_TRY(reasoning, required_text(message, "reasoning_content"));
        COMPLETION_DISCARD(draft.reason_result(std::move(reasoning)));
    }
    if (present(message, "content")) {
        auto const& content = message.at("content");
        if (content.is_string())
            COMPLETION_DISCARD(draft.append_result(content.get<std::string>()));
        else if (content.is_array()) {
            for (auto const& block : content) {
                COMPLETION_STATUS(require_fields_result(block, {"type", "text"}));
                COMPLETION_REQUIRE(block.contains("type") && (block.at("type") == "text" ||
                                                              block.at("type") == "output_text"),
                                   "unsupported completion block");
                COMPLETION_TRY(text, required_text(block, "text"));
                COMPLETION_DISCARD(draft.append_result(std::move(text)));
            }
        } else
            return semantic_error("invalid completion content");
    }
    if (present(message, "refusal")) {
        COMPLETION_TRY(refusal, required_text(message, "refusal"));
        COMPLETION_REQUIRE(refusal.empty() || !present(message, "tool_calls") ||
                               message.at("tool_calls").empty(),
                           "refusal cannot authorize a completion tool call");
        COMPLETION_DISCARD(draft.append_result(std::move(refusal)));
    }
    if (present(message, "tool_calls")) {
        auto const& calls = message.at("tool_calls");
        COMPLETION_REQUIRE(calls.is_array(), "invalid completion tool list");
        for (auto const& call : calls) {
            COMPLETION_TRY(typed, completion_call(call));
            COMPLETION_DISCARD(draft.call_result(std::move(typed)));
        }
    }
    return {};
}
inline ir::Finish completion_finish(completion_wire::FinishKind value, bool has_tools) noexcept {
    using enum completion_wire::FinishKind;
    if (value == length)
        return ir::Finish::length;
    if (value == filtered)
        return ir::Finish::content_filter;
    return value == tools || has_tools ? ir::Finish::tool_calls : ir::Finish::stop;
}
inline ir::Result<ir::Finish> completion_finish(std::string const& value, bool has_tools) {
    auto kind = completion_wire::FinishDfa::match(value);
    if (!kind)
        return semantic_error("unsupported completion finish");
    return completion_finish(*kind, has_tools);
}
class CompletionDecoder final {
    SemanticDraftCore draft;
    ResponsesUsage usage;
    ProviderResponseEvidence evidence;
    std::optional<std::int64_t> provider_sequence_;
    bool emit_evidence_ = false;
    ir::Json message = ir::Json::object();
    std::map<std::int64_t, ir::Json> tools;
    std::map<std::string, std::int64_t> indices;
    bool admit_reporting(std::optional<std::int64_t> sequence) noexcept {
        if (!sequence)
            return true;
        if (provider_sequence_ && *sequence <= *provider_sequence_)
            return false;
        provider_sequence_ = sequence;
        return true;
    }
    void identity_fact(std::string_view value, std::optional<std::string>& slot) {
        auto first = value.find_first_not_of(" \t\r\n\v\f");
        if (first == value.npos)
            return;
        value = value.substr(first, value.find_last_not_of(" \t\r\n\v\f") - first + 1);
        if (!slot || *slot != value) {
            slot = std::string(value);
            emit_evidence_ = true;
        }
    }
    void identity_facts(ProviderIdentity const& id) {
        identity_fact(id.generation, evidence.generation_id);
        identity_fact(id.model, evidence.returned_model);
        identity_fact(id.provider, evidence.actual_provider);
        identity_fact(id.tier, evidence.service_tier);
    }
    void report(ir::Json const& counters, ir::Json const& diagnostics, bool terminal) {
        if (counters.is_object()) {
            usage.observe(lease::access::make_ro(counters), terminal);
            evidence.usage = usage.snapshot();
            emit_evidence_ = true;
        }
        if (diagnostics.is_object()) {
            ir::Json safe = ir::Json::object();
            for (auto key : {"type", "reason", "comparison_response_id"})
                if (auto found = diagnostics.find(key); found != diagnostics.end())
                    safe[key] = *found;
            evidence.cache_diagnostics = std::move(safe);
            emit_evidence_ = true;
        }
    }
    void report_object(ir::Json const& object, bool terminal, bool identity) {
        if (!object.is_object())
            return;
        if (identity) {
            auto read = [&](char const* key, auto& slot) {
                if (auto found = object.find(key); found != object.end() && found->is_string())
                    identity_fact(found->template get_ref<std::string const&>(), slot);
            };
            read("id", evidence.generation_id);
            read("model", evidence.returned_model);
            read("provider", evidence.actual_provider);
            read("service_tier", evidence.service_tier);
        }
        auto counters = object.find("usage"), diagnostics = object.find("prompt_cache_diagnostics");
        static const ir::Json absent;
        report(counters == object.end() ? absent : *counters,
               diagnostics == object.end() ? absent : *diagnostics, terminal);
    }
    void report_json(ir::Json const& object, bool terminal) {
        if (!object.is_object())
            return;
        std::optional<std::int64_t> sequence;
        if (auto found = object.find("sequence_number"); found != object.end()) {
            if (found->is_number_unsigned()) {
                auto n = found->get<std::uint64_t>();
                if (n <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
                    sequence = static_cast<std::int64_t>(n);
            } else if (found->is_number_integer())
                sequence = found->get<std::int64_t>();
            else if (found->is_boolean())
                sequence = found->get<bool>() ? 1 : 0;
        }
        if (!admit_reporting(sequence))
            return;
        auto nested = object.find("response");
        if (nested == object.end())
            nested = object.find("message");
        if (nested != object.end())
            report_object(*nested, terminal, true);
        report_object(object, terminal,
                      object.contains("choices") || object.contains("output") ||
                          object.contains("content") || object.contains("steps"));
    }
    Failure failed(Failure error) {
        error.evidence = std::move(evidence);
        return error;
    }
    Failure provider_failed(ir::Json value) {
        bool final = false;
        if (auto choices = value.find("choices"); choices != value.end() && choices->is_array()) {
            final = choices->empty();
            for (auto const& choice : *choices)
                if (choice.is_object() &&
                    (choice.contains("message") || present(choice, "finish_reason")))
                    final = true;
        }
        report_json(value, final);
        return failed(provider_failure(std::move(value)));
    }
    ir::Status tool_deltas(ir::Json const& value) {
        COMPLETION_REQUIRE(value.is_array(), "invalid completion tool deltas");
        COMPLETION_REQUIRE(value.empty() || !draft.finish_reason(), "tool delta after finish");
        for (auto const& item : value) {
            COMPLETION_STATUS(require_fields_result(item, {"index", "id", "type", "function"}));
            std::string id;
            if (present(item, "id")) {
                COMPLETION_TRY(received, required_text(item, "id"));
                id = std::move(received);
            }
            std::int64_t index;
            if (present(item, "index")) {
                COMPLETION_TRY(received, required_counter(lease::access::make_ro(
                                                              static_cast<ir::Json const&>(item)),
                                                          "index"));
                index = received;
            } else if (!id.empty()) {
                if (auto it = indices.find(id); it != indices.end())
                    index = it->second;
                else {
                    COMPLETION_REQUIRE(tools.empty() ||
                                           tools.rbegin()->first !=
                                               std::numeric_limits<std::int64_t>::max(),
                                       "tool index overflow");
                    index = tools.empty() ? 0 : tools.rbegin()->first + 1;
                }
            } else
                return semantic_error("missing tool delta identity");
            COMPLETION_REQUIRE(tools.contains(index) || tools.size() < 128, "tool call limit");
            // Owned by the same stream writer; neither map entry escapes.
            auto& target = tools.try_emplace(index, ir::Json::object()).first->second;
            if (!id.empty()) {
                COMPLETION_REQUIRE(!blank(id) && (!present(target, "id") || target.at("id") == id),
                                   "tool call id changed");
                auto [it, inserted] = indices.emplace(id, index);
                COMPLETION_REQUIRE(inserted || it->second == index, "tool call id changed index");
                target["id"] = id;
            }
            if (present(item, "type")) {
                COMPLETION_REQUIRE(item.at("type") == "function",
                                   "unsupported completion tool delta");
                target["type"] = "function";
            }
            for (auto it = item.begin(); it != item.end(); ++it) {
                if (it.key() == "index" || it.key() == "id" || it.key() == "function" ||
                    it.key() == "type")
                    continue;
                if (!it->is_null() || !target.contains(it.key()))
                    target[it.key()] = *it;
            }
            if (present(item, "function")) {
                auto const& fn = item.at("function");
                COMPLETION_STATUS(require_fields_result(fn, {"name", "arguments"}));
                auto& dest = target["function"];
                if (dest.is_null())
                    dest = ir::Json::object();
                if (present(fn, "name")) {
                    COMPLETION_TRY(name, required_text(fn, "name"));
                    // OpenAI's SDK appends string deltas byte-for-byte. A repeated
                    // fragment may be part of a different tool name; never guess.
                    auto& accumulated = dest["name"];
                    if (accumulated.is_null())
                        accumulated = "";
                    accumulated.get_ref<std::string&>() += name;
                }
                if (present(fn, "arguments")) {
                    auto const& args = fn.at("arguments");
                    if (args.is_string()) {
                        auto& raw = dest["arguments"];
                        if (raw.is_null())
                            raw = "";
                        COMPLETION_REQUIRE(raw.is_string(), "mixed tool argument representations");
                        raw.get_ref<std::string&>() += args.get_ref<std::string const&>();
                    } else if (args.is_object() && !dest.contains("arguments"))
                        dest["arguments"] = args;
                    else
                        return semantic_error("invalid tool argument delta representation");
                }
                for (auto it = fn.begin(); it != fn.end(); ++it)
                    if (it.key() != "name" && it.key() != "arguments" &&
                        (!it->is_null() || !dest.contains(it.key())))
                        dest[it.key()] = *it;
            }
        }
        return {};
    }
    ir::Result<ObservationBatchCore> feed_result(EndpointConfig const& config,
                                                 http::SseEvent const& event) {
        if (event.data == "[DONE]")
            return ObservationBatchCore(std::move(*this).finish(config));
        COMPLETION_TRY(wire, completion_wire::parse(event.data));
        if (wire.provider_error) {
            COMPLETION_TRY(value, ir::parse_json(event.data));
            return ObservationBatchCore(provider_failed(std::move(value)));
        }
        if (admit_reporting(wire.sequence)) {
            report_object(wire.nested, wire.evidence_final, true);
            identity_facts(wire.identity);
            report(wire.usage, wire.diagnostics, wire.evidence_final);
        }
        COMPLETION_STATUS(draft.identity_fields_result(std::move(wire.identity)));
        if (!wire.choice_present)
            return ObservationBatchCore(Activity{});
        ObservationBatchCore observations;
        if (wire.delta) {
            auto& delta = *wire.delta;
            if (delta.assistant_role)
                message["role"] = "assistant";
            auto append = [&](char const* key, completion_wire::TextValue value,
                              bool reasoning) -> ir::Status {
                if (value.kind == completion_wire::TextKind::absent)
                    return {};
                if (value.kind == completion_wire::TextKind::null) {
                    if (!message.contains(key))
                        message[key] = nullptr;
                    return {};
                }
                auto& cumulative = message[key];
                if (cumulative.is_null())
                    cumulative = "";
                COMPLETION_REQUIRE(cumulative.is_string(), "invalid accumulated completion text");
                COMPLETION_TRY(observed, reasoning ? draft.reason_result(std::move(value.value))
                                                   : draft.append_result(std::move(value.value)));
                if (auto* text = std::get_if<TextDelta>(&observed))
                    cumulative.get_ref<std::string&>() += text->text;
                if (auto* thought = std::get_if<ReasoningDelta>(&observed))
                    cumulative.get_ref<std::string&>() += thought->text;
                return observations.add_result(std::move(observed));
            };
            COMPLETION_STATUS(append("reasoning_content", std::move(delta.reasoning), true));
            COMPLETION_STATUS(append("content", std::move(delta.content), false));
            COMPLETION_STATUS(append("refusal", std::move(delta.refusal), false));
            if (delta.tool_calls_present) {
                if (!delta.tool_calls.is_null())
                    COMPLETION_STATUS(tool_deltas(delta.tool_calls));
                if (tools.empty() && !message.contains("tool_calls"))
                    message["tool_calls"] = ir::Json::array();
            }
            for (auto it = delta.extras.begin(); it != delta.extras.end(); ++it)
                if (!it->is_null() || !message.contains(it.key()))
                    message[it.key()] = std::move(*it);
        }
        if (wire.finish) {
            auto reason = completion_finish(*wire.finish, !tools.empty());
            if (!draft.finish_reason() && reason == ir::Finish::tool_calls) {
                COMPLETION_REQUIRE(
                    !present(message, "refusal") || message.at("refusal").empty() ||
                        (message.at("refusal").is_string() &&
                         message.at("refusal").get_ref<std::string const&>().empty()),
                    "refusal cannot authorize a completion tool call");
                for (auto const& [index, tool] : tools) {
                    (void)index;
                    COMPLETION_TRY(call, completion_call(tool));
                    COMPLETION_TRY(observed, draft.call_result(std::move(call)));
                    COMPLETION_STATUS(observations.add_result(std::move(observed)));
                }
            }
            COMPLETION_STATUS(draft.mark_result(reason));
        }
        return observations;
    }
    ir::Result<ir::ResponseRef> finish_result(EndpointConfig const& config) && {
        message["role"] = "assistant";
        if (!tools.empty()) {
            message["tool_calls"] = ir::Json::array();
            for (auto& [index, tool] : tools) {
                (void)index;
                message["tool_calls"].push_back(std::move(tool));
            }
        }
        std::optional<ir::Json> source;
        if (draft.finish_reason() &&
            (*draft.finish_reason() == ir::Finish::length ||
             *draft.finish_reason() == ir::Finish::content_filter) &&
            !tools.empty()) {
            source = ir::Json{{"message", message}};
            message.erase("tool_calls");
        }
        SemanticDraftCore replay(draft.message_id());
        COMPLETION_STATUS(read_completion_message(replay, message));
        COMPLETION_TRY(matches, replay.matches_result(draft));
        COMPLETION_REQUIRE(matches, "completion replay semantics changed");
        auto accounting = usage.snapshot();
        return std::move(draft).seal_result(config, {{"message", std::move(message)}},
                                            std::move(accounting), std::move(source));
    }
    ir::Result<ir::ResponseRef> decode_result(EndpointConfig const& config, ir::Json value) {
        COMPLETION_REQUIRE(value.is_object() && value.contains("choices"),
                           "missing completion choices");
        auto const& choices = value.at("choices");
        COMPLETION_REQUIRE(choices.is_array() && choices.size() == 1,
                           "one completion choice required");
        auto const& choice = choices[0];
        COMPLETION_REQUIRE(choice.is_object() && choice.contains("message"),
                           "missing completion message");
        auto message = choice.at("message");
        COMPLETION_REQUIRE(message.is_object(), "invalid completion message");
        COMPLETION_REQUIRE(!present(message, "tool_calls") || message.at("tool_calls").is_array(),
                           "invalid completion tool list");
        COMPLETION_TRY(raw, required_text(choice, "finish_reason"));
        COMPLETION_TRY(reason, completion_finish(raw, present(message, "tool_calls") &&
                                                          !message.at("tool_calls").empty()));
        std::optional<ir::Json> source;
        if ((reason == ir::Finish::length || reason == ir::Finish::content_filter) &&
            present(message, "tool_calls") && !message.at("tool_calls").empty()) {
            source = ir::Json{{"message", message}};
            message.erase("tool_calls");
        }
        COMPLETION_STATUS(draft.identity_result(value));
        COMPLETION_STATUS(read_completion_message(draft, message));
        COMPLETION_STATUS(draft.mark_result(reason));
        auto accounting = usage.snapshot();
        return std::move(draft).seal_result(config, {{"message", std::move(message)}},
                                            std::move(accounting), std::move(source));
    }

  public:
    explicit CompletionDecoder(std::string id) : draft(std::move(id)) {}
    ObservationBatchCore feed(EndpointConfig const& config, http::SseEvent const& event) {
        emit_evidence_ = false;
        auto result = feed_result(config, event);
        if (auto* error = std::get_if<ir::Error>(&result))
            return failed(ir_protocol_failure(*error));
        auto batch = std::move(std::get<0>(result));
        if (emit_evidence_ && !evidence.empty() && !semantic_terminal(batch.first)) {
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
    static Observation decode(EndpointConfig const& config, ir::Json value, std::string id) {
        CompletionDecoder decoder(std::move(id));
        if (present(value, "error"))
            return decoder.provider_failed(std::move(value));
        decoder.report_json(value, true);
        auto result = decoder.decode_result(config, std::move(value));
        return response_observation(std::move(result), ReplayProof::exact,
                                    std::move(decoder.evidence));
    }
};
#undef COMPLETION_REQUIRE
#undef COMPLETION_STATUS
#undef COMPLETION_TRY
#undef COMPLETION_DISCARD
}
