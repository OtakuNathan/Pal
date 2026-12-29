#pragma once
#include "../../include/pal_native/json_write.hpp"
#include <utility>
#include "../../include/pal_native/transfer.hpp"
#include "codec_values.hpp"
#include "completion_event_parser.hpp"
#include "responses_usage.hpp"
#include <map>

// All inputs are untrusted wire values. Propagate typed failures before
// accessing fields or mutating a published response. Local JSON/part borrows
// below never survive an owner turn or escape the decoder.
namespace pal::native_v1::model::shapes {

inline DecodeResult<ir::ToolCall> completion_call(ir::Json const* value) {
    PAL_DECODE_STATUS(require_fields_result(value, {"id", "type", "function"}));
    PAL_DECODE_REQUIRE(!present(value, "type") || value->at("type") == "function",
                       "unsupported completion tool type");
    PAL_DECODE_REQUIRE(value->contains("function"), "missing completion tool function");
    auto const* fn = &value->at("function");
    PAL_DECODE_STATUS(require_fields_result(fn, {"name", "arguments"}));
    PAL_DECODE_TRY(id, required_text(value, "id"));
    PAL_DECODE_TRY(name, required_text(fn, "name"));
    ir::Json args = ir::Json::object();
    if (present(fn, "arguments")) {
        PAL_DECODE_TRY(decoded, decode_arguments_result(&fn->at("arguments")));
        wire_json::replace(&args, transfer::move(decoded));
    }
    return from_ir(
        typed_call_result(transfer::move(id), transfer::move(name), transfer::move(args)));
}
inline DecodeStatus read_completion_message(SemanticDraftCore* draft, ir::Json const* message) {
    PAL_DECODE_STATUS(require_fields_result(
        message, {"role", "content", "reasoning_content", "tool_calls", "refusal", "annotations"}));
    PAL_DECODE_REQUIRE(!present(message, "annotations") || message->at("annotations").is_array(),
                       "invalid completion annotations");
    PAL_DECODE_REQUIRE(message->contains("role") && message->at("role") == "assistant",
                       "non-assistant completion response");
    if (present(message, "reasoning_content")) {
        PAL_DECODE_TRY(reasoning, required_text(message, "reasoning_content"));
        PAL_DECODE_DISCARD(draft->reason_result(transfer::move(reasoning), false));
    }
    if (present(message, "content")) {
        auto const* content = &message->at("content");
        if (content->is_string())
            PAL_DECODE_DISCARD(draft->append_result(content->get<std::string>()));
        else if (content->is_array()) {
            for (auto block = content->cbegin(); block != content->cend(); ++block) {
                PAL_DECODE_STATUS(require_fields_result(&*block, {"type", "text"}));
                PAL_DECODE_REQUIRE(block->contains("type") && (block->at("type") == "text" ||
                                                               block->at("type") == "output_text"),
                                   "unsupported completion block");
                PAL_DECODE_TRY(text, required_text(&*block, "text"));
                PAL_DECODE_DISCARD(draft->append_result(transfer::move(text)));
            }
        } else
            return decode_error("invalid completion content");
    }
    if (present(message, "refusal")) {
        PAL_DECODE_TRY(refusal, required_text(message, "refusal"));
        PAL_DECODE_REQUIRE(refusal.empty() || !present(message, "tool_calls") ||
                               message->at("tool_calls").empty(),
                           "refusal cannot authorize a completion tool call");
        PAL_DECODE_DISCARD(draft->append_result(transfer::move(refusal)));
    }
    if (present(message, "tool_calls")) {
        auto const* calls = &message->at("tool_calls");
        PAL_DECODE_REQUIRE(calls->is_array(), "invalid completion tool list");
        for (auto call = calls->cbegin(); call != calls->cend(); ++call) {
            PAL_DECODE_TRY(typed, completion_call(&*call));
            PAL_DECODE_DISCARD(draft->call_result(transfer::move(typed)));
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
inline DecodeResult<ir::Finish> completion_finish(std::string const* value, bool has_tools) {
    auto kind = completion_wire::FinishDfa::match(*value);
    if (!kind)
        return decode_error("unsupported completion finish");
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
        provider_sequence_.emplace(*sequence);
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
            emit_evidence_ = true;
        }
    }
    void identity_facts(ProviderIdentity const* id) {
        identity_fact(id->generation, &evidence.generation_id);
        identity_fact(id->model, &evidence.returned_model);
        identity_fact(id->provider, &evidence.actual_provider);
        identity_fact(id->tier, &evidence.service_tier);
    }
    void report(ir::Json const* counters, ir::Json const* diagnostics, bool terminal) {
        if (counters->is_object()) {
            usage.observe(lease::access::make_ro(*counters), terminal);
            evidence.usage.emplace(usage.snapshot());
            emit_evidence_ = true;
        }
        if (diagnostics->is_object()) {
            ir::Json safe = ir::Json::object();
            for (auto key : {"type", "reason", "comparison_response_id"})
                if (auto found = diagnostics->find(key); found != diagnostics->end())
                    wire_json::put(&safe, key, *found);
            evidence.cache_diagnostics.emplace(transfer::move(safe));
            emit_evidence_ = true;
        }
    }
    void report_object(ir::Json const* object, bool terminal, bool identity) {
        if (!object->is_object())
            return;
        if (identity) {
            auto read = [object, this](char const* key, std::optional<std::string>* slot) {
                if (auto found = object->find(key); found != object->end() && found->is_string())
                    identity_fact(found->template get_ref<std::string const&>(), slot);
            };
            read("id", &evidence.generation_id);
            read("model", &evidence.returned_model);
            read("provider", &evidence.actual_provider);
            read("service_tier", &evidence.service_tier);
        }
        auto counters = object->find("usage"),
             diagnostics = object->find("prompt_cache_diagnostics");
        static const ir::Json absent;
        report(&(counters == object->end() ? absent : *counters),
               &(diagnostics == object->end() ? absent : *diagnostics), terminal);
    }
    void report_json(ir::Json const* object, bool terminal) {
        if (!object->is_object())
            return;
        std::optional<std::int64_t> sequence;
        if (auto found = object->find("sequence_number"); found != object->end()) {
            if (found->is_number_unsigned()) {
                auto n = found->get<std::uint64_t>();
                if (n <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
                    sequence.emplace(static_cast<std::int64_t>(n));
            } else if (found->is_number_integer())
                sequence.emplace(found->get<std::int64_t>());
            else if (found->is_boolean())
                sequence.emplace(found->get<bool>() ? 1 : 0);
        }
        if (!admit_reporting(sequence))
            return;
        auto nested = object->find(object->contains("response") ? "response" : "message");
        if (nested != object->end())
            report_object(&*nested, terminal, true);
        report_object(object, terminal,
                      object->contains("choices") || object->contains("output") ||
                          object->contains("content") || object->contains("steps"));
    }
    Failure failed(Failure error) {
        return reported_failure(transfer::move(error), std::exchange(evidence, {}));
    }
    Failure provider_failed(ir::Json value) {
        bool final = false;
        if (auto choices = value.find("choices"); choices != value.end() && choices->is_array()) {
            final = choices->empty();
            for (auto choice = (*choices).cbegin(); choice != (*choices).cend(); ++choice)
                if (choice->is_object() &&
                    (choice->contains("message") || present(&*choice, "finish_reason")))
                    final = true;
        }
        report_json(&value, final);
        return failed(provider_failure(transfer::move(value)));
    }
    DecodeStatus tool_deltas(ir::Json const* value) {
        PAL_DECODE_REQUIRE(value->is_array(), "invalid completion tool deltas");
        PAL_DECODE_REQUIRE(value->empty() || !draft.finish_reason(), "tool delta after finish");
        for (auto item = (*value).cbegin(); item != (*value).cend(); ++item) {
            PAL_DECODE_STATUS(require_fields_result(&*item, {"index", "id", "type", "function"}));
            std::string id;
            if (present(&*item, "id")) {
                PAL_DECODE_TRY(received, required_text(&*item, "id"));
                id.assign(transfer::move(received));
            }
            std::int64_t index;
            if (present(&*item, "index")) {
                PAL_DECODE_TRY(received, required_counter(lease::access::make_ro(*item), "index"));
                index = received;
            } else if (!id.empty()) {
                if (auto it = indices.find(id); it != indices.end())
                    index = it->second;
                else {
                    PAL_DECODE_REQUIRE(tools.empty() ||
                                           tools.rbegin()->first !=
                                               std::numeric_limits<std::int64_t>::max(),
                                       "tool index overflow");
                    index = tools.empty() ? 0 : tools.rbegin()->first + 1;
                }
            } else
                return decode_error("missing tool delta identity");
            PAL_DECODE_REQUIRE(tools.contains(index) || tools.size() < 128, "tool call limit");
            // Owned by the same stream writer; neither map entry escapes.
            auto* target = &tools.try_emplace(index, ir::Json::object()).first->second;
            if (!id.empty()) {
                PAL_DECODE_REQUIRE(!blank(id) && (!present(target, "id") || target->at("id") == id),
                                   "tool call id changed");
                auto [it, inserted] = indices.emplace(id, index);
                PAL_DECODE_REQUIRE(inserted || it->second == index, "tool call id changed index");
                wire_json::put(target, "id", id);
            }
            if (present(&*item, "type")) {
                PAL_DECODE_REQUIRE(item->at("type") == "function",
                                   "unsupported completion tool delta");
                wire_json::put(target, "type", "function");
            }
            for (auto it = item->begin(); it != item->end(); ++it) {
                if (it.key() == "index" || it.key() == "id" || it.key() == "function" ||
                    it.key() == "type")
                    continue;
                if (!it->is_null() || !target->contains(it.key()))
                    wire_json::put(target, it.key(), *it);
            }
            if (present(&*item, "function")) {
                auto const* fn = &item->at("function");
                PAL_DECODE_STATUS(require_fields_result(fn, {"name", "arguments"}));
                auto* dest = &(*target)["function"];
                if (dest->is_null())
                    wire_json::replace(dest, ir::Json::object());
                if (present(fn, "name")) {
                    PAL_DECODE_TRY(name, required_text(fn, "name"));
                    // OpenAI's SDK appends string deltas byte-for-byte. A repeated
                    // fragment may be part of a different tool name; never guess.
                    auto* accumulated = &(*dest)["name"];
                    if (accumulated->is_null())
                        wire_json::replace(accumulated, "");
                    accumulated->get_ref<std::string&>() += name;
                }
                if (present(fn, "arguments")) {
                    auto const* args = &fn->at("arguments");
                    if (args->is_string()) {
                        auto* raw = &(*dest)["arguments"];
                        if (raw->is_null())
                            wire_json::replace(raw, "");
                        PAL_DECODE_REQUIRE(raw->is_string(), "mixed tool argument representations");
                        raw->get_ref<std::string&>() += args->get_ref<std::string const&>();
                    } else if (args->is_object() && !dest->contains("arguments"))
                        wire_json::put(dest, "arguments", *args);
                    else
                        return decode_error("invalid tool argument delta representation");
                }
                for (auto it = fn->begin(); it != fn->end(); ++it)
                    if (it.key() != "name" && it.key() != "arguments" &&
                        (!it->is_null() || !dest->contains(it.key())))
                        wire_json::put(dest, it.key(), *it);
            }
        }
        return {};
    }
    DecodeResult<ObservationBatchCore> feed_result(EndpointConfig const* config,
                                                   http::SseEvent const* event) {
        if (event->data == "[DONE]")
            return ObservationBatchCore(finish(config));
        PAL_DECODE_TRY(wire, completion_wire::parse(event->data, ir::JsonScanMode::automatic));
        if (wire.provider_error) {
            PAL_DECODE_TRY(value, ir::parse_json(event->data));
            return ObservationBatchCore(provider_failed(transfer::move(value)));
        }
        if (admit_reporting(wire.sequence)) {
            report_object(&wire.nested, wire.evidence_final, true);
            identity_facts(&wire.identity);
            report(&wire.usage, &wire.diagnostics, wire.evidence_final);
        }
        PAL_DECODE_STATUS(draft.identity_fields_result(std::exchange(wire.identity, {})));
        if (!wire.choice_present)
            return ObservationBatchCore(Activity{});
        ObservationBatchCore observations;
        if (wire.delta) {
            auto* delta = &*wire.delta;
            if (delta->assistant_role)
                wire_json::put(&message, "role", "assistant");
            auto append = [this, out = &observations](char const* key,
                                                      completion_wire::TextValue value,
                                                      bool reasoning) -> DecodeStatus {
                if (value.kind == completion_wire::TextKind::absent)
                    return {};
                if (value.kind == completion_wire::TextKind::null) {
                    if (!message.contains(key))
                        wire_json::put(&message, key, nullptr);
                    return {};
                }
                auto* cumulative = &message[key];
                if (cumulative->is_null())
                    wire_json::replace(cumulative, "");
                PAL_DECODE_REQUIRE(cumulative->is_string(), "invalid accumulated completion text");
                PAL_DECODE_TRY(observed,
                               reasoning ? draft.reason_result(transfer::move(value).value, false)
                                         : draft.append_result(transfer::move(value).value));
                if (auto* text = std::get_if<TextDelta>(&observed))
                    cumulative->get_ref<std::string&>() += text->text;
                if (auto* thought = std::get_if<ReasoningDelta>(&observed))
                    cumulative->get_ref<std::string&>() += thought->text;
                PAL_DECODE_STATUS(out->add_result(transfer::move(observed)));
                return {};
            };
            PAL_DECODE_STATUS(
                append("reasoning_content", std::exchange(delta->reasoning, {}), true));
            PAL_DECODE_STATUS(append("content", std::exchange(delta->content, {}), false));
            PAL_DECODE_STATUS(append("refusal", std::exchange(delta->refusal, {}), false));
            if (delta->tool_calls_present) {
                if (!delta->tool_calls.is_null())
                    PAL_DECODE_STATUS(tool_deltas(&delta->tool_calls));
                if (tools.empty() && !message.contains("tool_calls"))
                    wire_json::put(&message, "tool_calls", ir::Json::array());
            }
            for (auto it = delta->extras.begin(); it != delta->extras.end(); ++it)
                if (!it->is_null() || !message.contains(it.key()))
                    wire_json::put(&message, it.key(), std::exchange(*it, {}));
        }
        if (wire.finish) {
            auto reason = completion_finish(*wire.finish, !tools.empty());
            if (!draft.finish_reason() && reason == ir::Finish::tool_calls) {
                PAL_DECODE_REQUIRE(
                    !present(&message, "refusal") || message.at("refusal").empty() ||
                        (message.at("refusal").is_string() &&
                         message.at("refusal").get_ref<std::string const&>().empty()),
                    "refusal cannot authorize a completion tool call");
                for (auto entry = tools.cbegin(); entry != tools.cend(); ++entry) {
                    PAL_DECODE_TRY(call, completion_call(&entry->second));
                    PAL_DECODE_TRY(observed, draft.call_result(transfer::move(call)));
                    PAL_DECODE_STATUS(observations.add_result(transfer::move(observed)));
                }
            }
            PAL_DECODE_STATUS(draft.mark_result(reason));
        }
        return observations;
    }
    DecodeResult<ir::ResponseRef> finish_result(EndpointConfig const* config) {
        wire_json::put(&message, "role", "assistant");
        if (!tools.empty()) {
            wire_json::put(&message, "tool_calls", ir::Json::array());
            for (auto entry = tools.begin(); entry != tools.end(); ++entry) {
                message["tool_calls"].push_back(std::exchange(entry->second, {}));
            }
        }
        std::optional<ir::Json> source;
        if (draft.finish_reason() &&
            (*draft.finish_reason() == ir::Finish::length ||
             *draft.finish_reason() == ir::Finish::content_filter) &&
            !tools.empty()) {
            source.emplace(ir::Json{{"message", message}});
            message.erase("tool_calls");
        }
        SemanticDraftCore replay(draft.message_id());
        PAL_DECODE_STATUS(read_completion_message(&replay, &message));
        PAL_DECODE_TRY(matches, replay.matches_result(&draft));
        PAL_DECODE_REQUIRE(matches, "completion replay semantics changed");
        auto accounting = usage.snapshot();
        return from_ir(draft.seal_result(config, {{"message", std::exchange(message, {})}},
                                         transfer::move(accounting), transfer::move(source), {}));
    }
    DecodeResult<ir::ResponseRef> decode_result(EndpointConfig const* config, ir::Json value) {
        PAL_DECODE_REQUIRE(value.is_object() && value.contains("choices"),
                           "missing completion choices");
        auto const* choices = &value.at("choices");
        PAL_DECODE_REQUIRE(choices->is_array() && choices->size() == 1,
                           "one completion choice required");
        auto const* choice = &(*choices)[0];
        PAL_DECODE_REQUIRE(choice->is_object() && choice->contains("message"),
                           "missing completion message");
        auto message = choice->at("message");
        PAL_DECODE_REQUIRE(message.is_object(), "invalid completion message");
        PAL_DECODE_REQUIRE(!present(&message, "tool_calls") || message.at("tool_calls").is_array(),
                           "invalid completion tool list");
        PAL_DECODE_TRY(raw, required_text(choice, "finish_reason"));
        PAL_DECODE_TRY(reason, completion_finish(&raw, present(&message, "tool_calls") &&
                                                           !message.at("tool_calls").empty()));
        std::optional<ir::Json> source;
        if ((reason == ir::Finish::length || reason == ir::Finish::content_filter) &&
            present(&message, "tool_calls") && !message.at("tool_calls").empty()) {
            source.emplace(ir::Json{{"message", message}});
            message.erase("tool_calls");
        }
        PAL_DECODE_STATUS(draft.identity_result(&value));
        PAL_DECODE_STATUS(read_completion_message(&draft, &message));
        PAL_DECODE_STATUS(draft.mark_result(reason));
        auto accounting = usage.snapshot();
        return from_ir(draft.seal_result(config, {{"message", transfer::move(message)}},
                                         transfer::move(accounting), transfer::move(source), {}));
    }

  public:
    explicit CompletionDecoder(std::string id) : draft(transfer::move(id)) {}
    ObservationBatchCore feed(EndpointConfig const* config, http::SseEvent const* event) {
        emit_evidence_ = false;
        auto result = feed_result(config, event);
        if (auto* error = std::get_if<DecodeIssue>(&result))
            return ObservationBatchCore(
                failed(protocol_issue(error->kind, std::string(error->diagnostic))));
        auto batch = std::get<0>(transfer::move(result));
        if (emit_evidence_ && !evidence.empty() && !semantic_terminal(&batch.first))
            batch.prepend_evidence(evidence);
        return batch;
    }
    Observation finish(EndpointConfig const* config) {
        auto result = finish_result(config);
        return response_observation(transfer::move(result), ReplayProof::exact,
                                    std::exchange(evidence, {}));
    }
    static Observation decode(EndpointConfig const* config, ir::Json value, std::string id) {
        CompletionDecoder decoder(transfer::move(id));
        if (present(&value, "error"))
            return decoder.provider_failed(transfer::move(value));
        decoder.report_json(&value, true);
        auto result = decoder.decode_result(config, transfer::move(value));
        return response_observation(transfer::move(result), ReplayProof::exact,
                                    std::exchange(decoder.evidence, {}));
    }
};
}
