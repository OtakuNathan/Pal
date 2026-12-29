#pragma once
#include "../../include/pal_native/json_write.hpp"
#include <utility>
#include "../../include/pal_native/transfer.hpp"
#include "codec_values.hpp"
#include "responses_usage.hpp"
#include "responses_event_parser.hpp"
#define SM_DEF "responses_item_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::model::shapes {

inline bool responses_evidence(ir::Json const* value, char const* name) {
    auto it = value->find(name);
    return it != value->end() && !it->is_null() && !it->empty();
}
inline DecodeStatus response_annotation(ir::Json const* annotation) {
    PAL_DECODE_TRY(type, required_text(annotation, "type"));
    PAL_DECODE_REQUIRE(official_wire::ResponsesAnnotation::match(type),
                       "unknown responses annotation type");
    return {};
}
inline DecodeStatus response_logprob(ir::Json const* value, bool top) {
    PAL_DECODE_REQUIRE(value->is_object() && value->contains("token") &&
                           value->at("token").is_string() && value->contains("logprob") &&
                           value->at("logprob").is_number(),
                       "invalid responses log probability");
    if (value->contains("bytes")) {
        auto const* bytes = &value->at("bytes");
        PAL_DECODE_REQUIRE(bytes->is_array(), "invalid responses log probability bytes");
        for (auto byte = bytes->cbegin(); byte != bytes->cend(); ++byte)
            PAL_DECODE_REQUIRE(byte->is_number_integer() && *byte >= 0 && *byte <= 255,
                               "invalid responses log probability byte");
    }
    if (value->contains("top_logprobs")) {
        PAL_DECODE_REQUIRE(!top && value->at("top_logprobs").is_array(),
                           "invalid responses top log probabilities");
        {
            auto const* list_entry = &value->at("top_logprobs");
            for (auto entry = list_entry->cbegin(); entry != list_entry->cend(); ++entry)
                PAL_DECODE_STATUS(response_logprob(&*entry, true));
        }
    }
    return {};
}
inline DecodeStatus response_logprobs(ir::Json const* list) {
    PAL_DECODE_REQUIRE(list->is_array(), "invalid responses log probabilities");
    for (auto entry = list->cbegin(); entry != list->cend(); ++entry)
        PAL_DECODE_STATUS(response_logprob(&*entry, false));
    return {};
}
// Event ResponseLogProb and terminal LogProb differ: the final object can
// additionally carry token bytes. Compare observed evidence, never demand
// that the stream invented fields it did not contain.
inline bool response_logprob_matches(ir::Json const* left, ir::Json const* right) {
    if (!right->is_object())
        return false;
    for (auto field : {"token", "logprob", "bytes"})
        if (left->contains(field) &&
            (!right->contains(field) || left->at(field) != right->at(field)))
            return false;
    if (left->contains("top_logprobs")) {
        if (!right->contains("top_logprobs") || !right->at("top_logprobs").is_array() ||
            left->at("top_logprobs").size() != right->at("top_logprobs").size())
            return false;
        for (std::size_t i = 0; i < left->at("top_logprobs").size(); ++i)
            if (!response_logprob_matches(&left->at("top_logprobs")[i],
                                          &right->at("top_logprobs")[i]))
                return false;
    }
    return true;
}
inline bool response_logprob_prefix(ir::Json const* left, ir::Json const* right) {
    if (!right->is_array() || right->size() < left->size())
        return false;
    for (std::size_t i = 0; i < left->size(); ++i)
        if (!response_logprob_matches(&(*left)[i], &(*right)[i]))
            return false;
    return true;
}
inline bool response_metadata_prefix(ir::Json const* left, ir::Json const* right) {
    for (auto name : {"annotations", "logprobs"}) {
        if (!present(left, name) || left->at(name).empty())
            continue;
        if (!present(right, name) || !right->at(name).is_array() ||
            right->at(name).size() < left->at(name).size())
            return false;
        if (std::string_view(name) == "logprobs") {
            if (!response_logprob_prefix(&left->at(name), &right->at(name)))
                return false;
        } else
            for (std::size_t i = 0; i < left->at(name).size(); ++i)
                if (left->at(name)[i] != right->at(name)[i])
                    return false;
    }
    return true;
}
inline DecodeResult<std::string> response_block_text(ir::Json const* block, bool reasoning,
                                                     bool raw_reasoning) {
    PAL_DECODE_TRY(type, required_text(block, "type"));
    if (!reasoning && type == "refusal") {
        PAL_DECODE_STATUS(require_fields_result(block, {"type", "refusal"}));
        return from_ir(required_text(block, "refusal"));
    }
    PAL_DECODE_REQUIRE(type == (raw_reasoning ? "reasoning_text"
                                : reasoning   ? "summary_text"
                                              : "output_text"),
                       "unsupported responses block");
    if (reasoning)
        PAL_DECODE_STATUS(require_fields_result(block, {"type", "text"}));
    else {
        PAL_DECODE_STATUS(
            require_fields_result(block, {"type", "text", "annotations", "logprobs"}));
        for (auto name : {"annotations", "logprobs"})
            PAL_DECODE_REQUIRE(!present(block, name) || block->at(name).is_array(),
                               "invalid responses text metadata");
        if (present(block, "logprobs"))
            PAL_DECODE_STATUS(response_logprobs(&block->at("logprobs")));
        if (present(block, "annotations")) {
            auto const* list_annotation = &block->at("annotations");
            for (auto annotation = list_annotation->cbegin(); annotation != list_annotation->cend();
                 ++annotation)
                PAL_DECODE_STATUS(response_annotation(&*annotation));
        }
    }
    return from_ir(required_text(block, "text"));
}
inline DecodeStatus response_header(ir::Json const* item, bool active) {
    PAL_DECODE_REQUIRE(item->is_object(), "invalid responses item");
    PAL_DECODE_REQUIRE(!present(item, "id") || item->at("id").is_string(),
                       "invalid output item id");
    if (present(item, "status")) {
        auto const* status = &item->at("status");
        PAL_DECODE_REQUIRE(*status == "completed" || *status == "incomplete" ||
                               (active && *status == "in_progress"),
                           "unsupported output item status");
    }
    return {};
}
// Validate the array in place; do not return a borrow of item storage.
inline DecodeStatus response_blocks(ir::Json const* item, bool reasoning, bool active) {
    PAL_DECODE_STATUS(response_header(item, active));
    if (reasoning) {
        PAL_DECODE_STATUS(require_fields_result(item, {"type", "id", "status", "summary", "content",
                                                       "encrypted_content", "namespace"}));
        PAL_DECODE_REQUIRE(!present(item, "content") || item->at("content").is_array(),
                           "invalid raw reasoning content");
        PAL_DECODE_REQUIRE(item->contains("type") && item->at("type") == "reasoning",
                           "invalid reasoning item");
        PAL_DECODE_REQUIRE(!present(item, "encrypted_content") ||
                               item->at("encrypted_content").is_string(),
                           "invalid encrypted reasoning");
        if (!present(item, "summary"))
            return {};
    } else {
        PAL_DECODE_STATUS(require_fields_result(
            item, {"type", "id", "role", "status", "content", "namespace", "phase"}));
        PAL_DECODE_REQUIRE(!present(item, "phase") || item->at("phase") == "commentary" ||
                               item->at("phase") == "final_answer",
                           "invalid responses message phase");
        PAL_DECODE_REQUIRE(item->contains("type") && item->at("type") == "message" &&
                               (!present(item, "role") || item->at("role") == "assistant"),
                           "unsupported responses message");
    }
    const char* key = reasoning ? "summary" : "content";
    PAL_DECODE_REQUIRE(item->contains(key) && item->at(key).is_array(),
                       "invalid responses content");
    return {};
}
inline DecodeStatus response_call_header(ir::Json const* item, bool active) {
    PAL_DECODE_STATUS(response_header(item, active));
    PAL_DECODE_STATUS(require_fields_result(item, {"type", "id", "status", "call_id", "name",
                                                   "arguments", "namespace", "async", "caller"}));
    PAL_DECODE_REQUIRE(!present(item, "async") ||
                           (item->at("async").is_boolean() && !item->at("async").get<bool>()),
                       "asynchronous responses tool call is outside the direct client profile");
    if (present(item, "caller")) {
        auto const* caller = &item->at("caller");
        PAL_DECODE_STATUS(require_fields_result(caller, {"type"}));
        PAL_DECODE_REQUIRE(caller->contains("type") && caller->at("type") == "direct",
                           "responses tool caller has no direct client authority");
    }
    PAL_DECODE_TRY(id, required_text(item, "call_id"));
    PAL_DECODE_TRY(name, required_text(item, "name"));
    PAL_DECODE_REQUIRE(item->contains("type") && item->at("type") == "function_call" &&
                           !blank(id) && !blank(name),
                       "invalid responses call");
    PAL_DECODE_REQUIRE(!present(item, "arguments") || item->at("arguments").is_string() ||
                           item->at("arguments").is_object(),
                       "invalid responses argument representation");
    return {};
}
inline bool response_incomplete_call(ir::Json const* item) {
    return item->is_object() && item->contains("type") && item->at("type") == "function_call" &&
           item->contains("status") && item->at("status") == "incomplete";
}
inline DecodeResult<ir::ToolCall> response_call(ir::Json const* item) {
    PAL_DECODE_STATUS(response_call_header(item, false));
    PAL_DECODE_REQUIRE(!response_incomplete_call(item),
                       "incomplete responses call has no execution authority");
    ir::Json args = ir::Json::object();
    if (present(item, "arguments")) {
        PAL_DECODE_TRY(decoded, decode_arguments_result(&item->at("arguments")));
        wire_json::replace(&args, transfer::move(decoded));
    }
    return from_ir(typed_call_result(item->at("call_id").get<std::string>(),
                                     item->at("name").get<std::string>(), transfer::move(args)));
}
inline DecodeResult<std::string> response_item_id(SemanticDraftCore const* draft,
                                                  ir::Json const* item, std::size_t index) {
    PAL_DECODE_TRY(type, required_text(item, "type"));
    PAL_DECODE_REQUIRE(!present(item, "id") || item->at("id").is_string(),
                       "invalid output item id");
    if (type == "function_call" &&
        (!present(item, "id") || item->at("id").get_ref<std::string const&>().empty()))
        return from_ir(required_text(item, "call_id"));
    return from_ir(item_identity_result(draft, item, index));
}
inline DecodeStatus validate_model_item(EndpointConfig const* config, ir::Json const* item) {
    if (config->wire_policy) {
        PAL_DECODE_STATUS(
            (*config->wire_policy)->validate_response_item(lease::access::make_ro(*item)));
        return {};
    }
    if (item->contains("namespace"))
        return decode_error("unbound response item namespace");
    return {};
}
inline DecodeResult<ObservationBatchCore>
read_response_item(EndpointConfig const* config, SemanticDraftCore* draft, ir::Json const* item,
                   std::size_t index, bool commit, bool open) {
    PAL_DECODE_STATUS(validate_model_item(config, item));
    PAL_DECODE_TRY(type, required_text(item, "type"));
    ObservationBatchCore observations;
    ItemKind kind;
    std::optional<std::string> call_id;
    if (type == "function_call") {
        PAL_DECODE_STATUS(response_call_header(item, open));
        kind = ItemKind::tool_call;
        if (!open) {
            PAL_DECODE_TRY(call, response_call(item));
            call_id.emplace(call.call_id);
            PAL_DECODE_TRY(value, draft->call_result(transfer::move(call)));
            PAL_DECODE_STATUS(observations.add_result(transfer::move(value)));
        }
    } else if (type == "message" || type == "reasoning") {
        bool reasoning = type == "reasoning";
        kind = reasoning ? ItemKind::reasoning : ItemKind::message;
        PAL_DECODE_STATUS(response_blocks(item, reasoning, open));
        for (auto key : {"summary", "content"}) {
            bool summary = std::string_view(key) == "summary";
            if ((summary && !reasoning) || !present(item, key))
                continue;
            {
                auto const* list_block = &item->at(key);
                for (auto block = list_block->cbegin(); block != list_block->cend(); ++block) {
                    PAL_DECODE_TRY(text,
                                   response_block_text(&*block, reasoning, reasoning && !summary));
                    PAL_DECODE_TRY(value, reasoning
                                              ? draft->reason_result(transfer::move(text), false)
                                              : draft->append_result(transfer::move(text)));
                    PAL_DECODE_STATUS(observations.add_result(transfer::move(value)));
                }
            }
        }
    } else
        return decode_error(official_wire::ResponsesOutputItem::match(type)
                                ? "documented responses item is outside the admitted profile"
                                : "unknown responses output item");
    if (commit) {
        PAL_DECODE_TRY(id, response_item_id(draft, item, index));
        PAL_DECODE_TRY(value,
                       draft->commit_result(transfer::move(id), kind, transfer::move(call_id)));
        PAL_DECODE_STATUS(observations.add_result(transfer::move(value)));
    }
    return observations;
}
inline DecodeResult<bool> same_response_content(EndpointConfig const* config, ir::Json const* left,
                                                ir::Json const* right, bool active) {
    PAL_DECODE_STATUS(validate_model_item(config, left));
    PAL_DECODE_STATUS(validate_model_item(config, right));
    PAL_DECODE_TRY(kind, required_text(left, "type"));
    PAL_DECODE_TRY(right_kind, required_text(right, "type"));
    if (kind != right_kind)
        return false;
    if (kind == "function_call") {
        PAL_DECODE_STATUS(response_call_header(left, active));
        if (response_incomplete_call(right)) {
            // Partial function arguments may not be valid JSON. They have no
            // execution authority; validate identity and raw evidence only.
            PAL_DECODE_STATUS(response_call_header(right, false));
            PAL_DECODE_REQUIRE(present(right, "arguments"),
                               "incomplete responses call has no argument receipt");
            if (!active && !response_incomplete_call(left))
                return false;
            if (left->at("call_id") != right->at("call_id") ||
                left->at("name") != right->at("name"))
                return false;
            return (active && (!present(left, "arguments") || left->at("arguments").empty())) ||
                   (present(left, "arguments") && left->at("arguments") == right->at("arguments"));
        }
        if (response_incomplete_call(left))
            return false;
        PAL_DECODE_TRY(call, response_call(right));
        if (left->at("call_id") != call.call_id || left->at("name") != call.name)
            return false;
        if (active && (!present(left, "arguments") || left->at("arguments").empty() ||
                       (left->at("arguments").is_string() &&
                        left->at("arguments").get_ref<std::string const&>().empty())))
            return true;
        if (!present(left, "arguments"))
            return call.arguments.empty();
        if (left->at("arguments").is_string() && present(right, "arguments") &&
            right->at("arguments").is_string() && left->at("arguments") == right->at("arguments"))
            return true;
        PAL_DECODE_TRY(args, decode_arguments_result(&left->at("arguments")));
        return equivalent_json(&args, &call.arguments);
    }
    bool reasoning = kind == "reasoning";
    PAL_DECODE_STATUS(response_blocks(left, reasoning, active));
    PAL_DECODE_STATUS(response_blocks(right, reasoning, false));
    // The provider phase is optional replay evidence, not an executable item.
    // A later receipt may add the field, but cannot contradict an observed phase.
    if (!reasoning && present(left, "phase") && present(right, "phase") &&
        left->at("phase") != right->at("phase"))
        return false;
    for (auto key : {"summary", "content"}) {
        bool summary = std::string_view(key) == "summary";
        if (summary && !reasoning)
            continue;
        auto n = present(left, key) ? left->at(key).size() : 0,
             m = present(right, key) ? right->at(key).size() : 0;
        if (n != m)
            return false;
        for (std::size_t i = 0; i < n; ++i) {
            PAL_DECODE_TRY(
                a, response_block_text(&left->at(key)[i], reasoning, reasoning && !summary));
            PAL_DECODE_TRY(
                b, response_block_text(&right->at(key)[i], reasoning, reasoning && !summary));
            if (left->at(key)[i].at("type") != right->at(key)[i].at("type") || a != b ||
                !response_metadata_prefix(&left->at(key)[i], &right->at(key)[i]))
                return false;
        }
    }
    // Encrypted reasoning is an opaque receipt, not the item's identity
    // or visible content. Real provider traces replace it at both item-done
    // and terminal (even with equal ciphertext length). Keep the final
    // typed value while requiring exact identity and semantic text above.
    // A later omission must not silently discard already supplied reasoning.
    if (reasoning && present(left, "encrypted_content") &&
        !left->at("encrypted_content").get_ref<std::string const&>().empty() &&
        (!present(right, "encrypted_content") ||
         right->at("encrypted_content").get_ref<std::string const&>().empty()))
        return false;
    return true;
}
struct ResponsesItemMachine final : jacquard::ResponsesItemPhase::Machine<ResponsesItemMachine> {

    using Hooks = jacquard::overload<jacquard::no_hook, jacquard::allow_all>;
};
static_assert(ResponsesItemMachine::validate_rulebook());

class ResponsesDecoder final {
    using Phase = ResponsesItemMachine;
    Phase phase;
    SemanticDraftCore draft;
    ResponsesUsage usage;
    ProviderResponseEvidence evidence;
    bool emit_evidence_ = false;
    bool terminal_output_proven_ = false;
    ir::Json items = ir::Json::array();
    std::optional<ir::Json> active;
    enum class BlockLane : std::uint8_t { content, summary };
    BlockLane active_block_lane = BlockLane::content;
    std::optional<std::int64_t> sequence;
    template <Phase::Event E> void transition() noexcept {
        if (!phase.dispatch<E>()) {
            std::fputs("native responses item phase invariant\n", stderr);
            std::terminate();
        }
    }
    bool item_open() const noexcept {
        auto s = phase.state();
        return s == Phase::State::ItemOpen || s == Phase::State::BlockOpen ||
               s == Phase::State::BlockTextDone || s == Phase::State::ArgumentsDone;
    }
    DecodeStatus observe_evidence(ir::Json const* value, bool final, bool identity) {
        if (!value->is_object())
            return {};
        if (identity) {
            auto read = [value](char const* key, std::optional<std::string>* target) {
                auto found = value->find(key);
                if (found == value->end() || !found->is_string())
                    return;
                auto const* raw = &found->get_ref<std::string const&>();
                auto first = raw->find_first_not_of(" \t\r\n\v\f");
                if (first != std::string::npos)
                    target->emplace(
                        raw->substr(first, raw->find_last_not_of(" \t\r\n\v\f") - first + 1));
            };
            read("id", &evidence.generation_id);
            read("model", &evidence.returned_model);
            read("provider", &evidence.actual_provider);
            read("service_tier", &evidence.service_tier);
        }
        if (auto reasoning = value->find("reasoning");
            reasoning != value->end() && reasoning->is_object()) {
            if (auto mode = reasoning->find("context");
                mode != reasoning->end() && mode->is_string()) {
                auto const* raw = &mode->get_ref<std::string const&>();
                auto first = raw->find_first_not_of(" \t\r\n\v\f");
                if (first != std::string::npos) {
                    evidence.reasoning_context.emplace(
                        raw->substr(first, raw->find_last_not_of(" \t\r\n\v\f") - first + 1));
                    PAL_DECODE_STATUS(draft.reasoning_context_result(*evidence.reasoning_context));
                }
            }
        }
        if (auto transforms = value->find("input_transformations");
            transforms != value->end() && transforms->is_array() &&
            (final || !transforms->empty())) {
            std::vector<InputTransformation> safe;
            safe.reserve(transforms->size());
            for (auto item = (*transforms).cbegin(); item != (*transforms).cend(); ++item) {
                if (!item->is_object())
                    continue;
                auto field = [item](char const* key) -> std::optional<std::string> {
                    auto found = item->find(key);
                    if (found == item->end() || !found->is_string())
                        return {};
                    return found->get<std::string>();
                };
                safe.push_back({field("id"), field("action"), field("reason"), field("type")});
            }
            evidence.input_transformations.emplace(transfer::move(safe));
        }
        if (final) {
            if (auto output = value->find("output"); output != value->end() && output->is_array()) {
                std::vector<std::string> ids;
                for (auto item = (*output).cbegin(); item != (*output).cend(); ++item)
                    if (item->is_object() && present(&*item, "type") &&
                        item->at("type") == "reasoning" && present(&*item, "id") &&
                        item->at("id").is_string())
                        ids.push_back(item->at("id").get<std::string>());
                evidence.output_reasoning_ids.emplace(transfer::move(ids));
            }
        }
        if (auto diagnostics = value->find("prompt_cache_diagnostics");
            diagnostics != value->end() && diagnostics->is_object()) {
            ir::Json safe = ir::Json::object();
            for (auto key : {"type", "reason", "comparison_response_id"})
                if (auto found = diagnostics->find(key); found != diagnostics->end())
                    wire_json::put(&safe, key, *found);
            for (auto key : {"comparison_reusable_tokens", "cache_missed_tokens"})
                if (auto found = diagnostics->find(key);
                    found != diagnostics->end() &&
                    (found->is_number_unsigned() ||
                     (found->is_number_integer() && found->get<std::int64_t>() >= 0)))
                    wire_json::put(&safe, key, *found);
            evidence.cache_diagnostics.emplace(transfer::move(safe));
        }
        return {};
    }
    void observe_usage(ir::Json const* value, bool final) {
        if (auto found = value->find("usage"); found != value->end() && found->is_object()) {
            usage.observe(lease::access::make_ro(*found), final);
            evidence.usage.emplace(usage.snapshot());
        }
    }
    DecodeStatus observe_reporting(ir::Json const* value, bool final, bool identity) {
        observe_usage(value, final);
        return observe_evidence(value, final, identity);
    }
    DecodeStatus observe(ir::Json const* value, bool final) {
        // Preserve counters even if semantic identity is refused. Never adopt
        // a foreign identity, and never fold the same usage observation twice.
        observe_usage(value, final);
        PAL_DECODE_STATUS(draft.identity_result(value));
        return observe_evidence(value, final, true);
    }
    void observe_terminal_usage(ir::Json const* response, ir::Json const* outer) {
        observe_usage(response, true);
        if (outer)
            observe_usage(outer, true);
    }
    DecodeStatus observe_terminal_identity(ir::Json const* response, ir::Json const* outer) {
        PAL_DECODE_STATUS(draft.identity_result(response));
        PAL_DECODE_STATUS(observe_evidence(response, true, true));
        return outer && outer->is_object()
                   ? observe_evidence(outer, true, outer->contains("output"))
                   : DecodeStatus{};
    }
    DecodeStatus observe_outer(ir::Json const* value, bool final) {
        if (!value->is_object())
            return {};
        return observe_reporting(value, final, value->contains("output"));
    }
    Failure failed(Failure failure) {
        return reported_failure(transfer::move(failure), std::exchange(evidence, {}));
    }
    Failure provider_failed(ir::Json value, bool final) {
        // Retain the original provider refusal even when its optional reporting
        // fields are malformed; observed facts never turn failure into success.
        if (auto nested = value.find("response"); nested != value.end() && nested->is_object()) {
            if (auto error = observe_reporting(&*nested, final, true))
                return failed(protocol_issue(error->kind, std::string(error->diagnostic)));
        }
        if (auto error = observe_outer(&value, final))
            return failed(protocol_issue(error->kind, std::string(error->diagnostic)));
        return failed(provider_failure(transfer::move(value)));
    }
    DecodeStatus index_check(responses_wire::Event const* event) const {
        PAL_DECODE_REQUIRE(item_open() && active && std::uint64_t(event->output) == items.size(),
                           "responses event outside active item");
        PAL_DECODE_REQUIRE(!event->item_id ||
                               (present(&*active, "id") && active->at("id") == *event->item_id),
                           "responses event item identity mismatch");
        return {};
    }
    DecodeStatus block_check(responses_wire::Event const* event, bool summary,
                             bool reasoning) const {
        PAL_DECODE_STATUS(index_check(event));
        auto s = phase.state();
        PAL_DECODE_REQUIRE(s == Phase::State::BlockOpen || s == Phase::State::BlockTextDone,
                           "responses event outside active block");
        PAL_DECODE_REQUIRE(active->at("type") == (reasoning ? "reasoning" : "message") &&
                               active_block_lane ==
                                   (summary ? BlockLane::summary : BlockLane::content),
                           "responses event outside active block");
        auto const* array = &active->at(summary ? "summary" : "content");
        auto index = summary ? event->summary : event->content;
        PAL_DECODE_REQUIRE(!array->empty() && std::uint64_t(index) == array->size() - 1,
                           "responses event outside active block");
        return {};
    }
    DecodeResult<ir::ResponseRef> settle(EndpointConfig const* config, ir::Json payload,
                                         ir::Finish finish) {
        auto const* response = &payload;
        PAL_DECODE_REQUIRE(!item_open() && !active &&
                               (phase.state() == Phase::State::Waiting ||
                                phase.state() == Phase::State::BetweenItems),
                           "responses terminal with unclosed item");
        if (present(response, "output")) {
            auto const* final = &response->at("output");
            PAL_DECODE_REQUIRE(final->is_array(), "invalid responses output");
            if (items.empty()) {
                for (auto item = (*final).cbegin(); item != (*final).cend(); ++item) {
                    if (response_incomplete_call(&*item)) {
                        PAL_DECODE_REQUIRE(finish == ir::Finish::length ||
                                               finish == ir::Finish::content_filter,
                                           "incomplete response item in successful terminal");
                        PAL_DECODE_STATUS(validate_model_item(config, &*item));
                        PAL_DECODE_STATUS(response_call_header(&*item, false));
                        PAL_DECODE_REQUIRE(present(&*item, "arguments"),
                                           "incomplete responses call has no argument receipt");
                    } else {
                        PAL_DECODE_TRY(read, read_response_item(config, &draft, &*item,
                                                                items.size(), true, false));
                        (void)read;
                    }
                    items.push_back(*item);
                }
            } else {
                PAL_DECODE_REQUIRE(final->size() == items.size(),
                                   "responses terminal output count mismatch");
                for (std::size_t i = 0; i < items.size(); ++i) {
                    PAL_DECODE_TRY(a, response_item_id(&draft, &items[i], i));
                    PAL_DECODE_TRY(b, response_item_id(&draft, &final->at(i), i));
                    PAL_DECODE_REQUIRE(a == b, "responses item identity changed");
                    PAL_DECODE_TRY(same,
                                   same_response_content(config, &items[i], &final->at(i), false));
                    PAL_DECODE_REQUIRE(same, "responses final item content mismatch");
                }
                wire_json::replace(&items, *final);
            }
        }
        if (finish == ir::Finish::stop)
            for (auto item = items.cbegin(); item != items.cend(); ++item)
                PAL_DECODE_REQUIRE(!present(&*item, "status") || item->at("status") == "completed",
                                   "incomplete response item in successful terminal");
        if (finish == ir::Finish::stop && draft.has_tools())
            finish = ir::Finish::tool_calls;
        PAL_DECODE_STATUS(draft.mark_result(finish));
        std::optional<ir::Json> source;
        if (finish == ir::Finish::length || finish == ir::Finish::content_filter) {
            if ([this] {
                    for (auto item = items.cbegin(); item != items.cend(); ++item)
                        if (response_incomplete_call(&*item))
                            return true;
                    return false;
                }()) {
                source.emplace(ir::Json{{"output", items}});
                auto kept = items.begin();
                for (auto item = items.begin(); item != items.end(); ++item) {
                    if (response_incomplete_call(&*item))
                        continue;
                    if (kept != item)
                        kept->swap(*item);
                    ++kept;
                }
                items.erase(kept, items.end());
            }
        }
        auto accounting = usage.snapshot();
        auto result =
            from_ir(draft.seal_result(config, {{"output", std::exchange(items, {})}},
                                      transfer::move(accounting), transfer::move(source), {}));
        if (std::holds_alternative<ir::ResponseRef>(result)) {
            terminal_output_proven_ =
                (finish == ir::Finish::stop || finish == ir::Finish::tool_calls) &&
                present(response, "output") && response->at("output").is_array() &&
                !response->at("output").empty();
            transition<Phase::Event::Settle>();
        }
        return result;
    }
    // Only an explicit output-token limit establishes length-recovery authority.
    // Other documented incomplete reasons are terminal provider evidence, not
    // interchangeable with truncation. Missing reason is legal but ambiguous.
    DecodeResult<Observation> settle_terminal(EndpointConfig const* config, ir::Json payload,
                                              bool incomplete, std::optional<ir::Json> envelope) {
        auto const* response = &payload;
        auto const* outer = envelope ? &*envelope : nullptr;
        auto finish = ir::Finish::stop;
        if (incomplete) {
            auto reason = std::string{};
            if (present(response, "incomplete_details")) {
                auto const* details = &response->at("incomplete_details");
                PAL_DECODE_REQUIRE(details->is_object(), "invalid responses incomplete details");
                if (details->contains("reason")) {
                    PAL_DECODE_TRY(value, required_text(details, "reason"));
                    PAL_DECODE_REQUIRE(official_wire::ResponsesIncompleteReason::match(value),
                                       "unknown responses incomplete reason");
                    reason.assign(transfer::move(value));
                }
            }
            if (reason == "max_output_tokens")
                finish = ir::Finish::length;
            else if (reason == "content_filter")
                finish = ir::Finish::content_filter;
            else {
                PAL_DECODE_STATUS(observe_terminal_identity(response, outer));
                return Observation(failed(provider_failure(transfer::move(payload))));
            }
        }
        PAL_DECODE_STATUS(observe_terminal_identity(response, outer));
        auto result = settle(config, transfer::move(payload), finish);
        return response_observation(transfer::move(result), ReplayProof::exact,
                                    std::exchange(evidence, {}));
    }
    DecodeResult<ObservationBatchCore> close_item(EndpointConfig const* config, ir::Json final) {
        PAL_DECODE_REQUIRE(active && item_open(), "responses closure without active item");
        const bool implicit_block_close = phase.state() == Phase::State::BlockOpen ||
                                          phase.state() == Phase::State::BlockTextDone;
        PAL_DECODE_REQUIRE(phase.state() == Phase::State::ItemOpen ||
                               phase.state() == Phase::State::ArgumentsDone || implicit_block_close,
                           "responses item closed before block");
        PAL_DECODE_TRY(a, response_item_id(&draft, &*active, items.size()));
        PAL_DECODE_TRY(id, response_item_id(&draft, &final, items.size()));
        PAL_DECODE_REQUIRE(a == id, "responses item identity changed");
        if (phase.state() == Phase::State::ArgumentsDone && !response_incomplete_call(&final)) {
            PAL_DECODE_REQUIRE(present(&final, "arguments"),
                               "responses completed arguments missing");
            PAL_DECODE_TRY(a_args, decode_arguments_result(&active->at("arguments")));
            PAL_DECODE_TRY(b_args, decode_arguments_result(&final.at("arguments")));
            PAL_DECODE_REQUIRE(equivalent_json(&a_args, &b_args),
                               "responses completed arguments changed");
        }
        PAL_DECODE_TRY(same, same_response_content(config, &*active, &final, true));
        PAL_DECODE_REQUIRE(same, "responses item content mismatch");
        // The upstream SDK accepts the final item as authoritative closure
        // even when content_part.done is absent. Only an exact verified
        // final item can close the pending block through the existing
        // Jacquard CloseBlock transition; no speculative part is committed.
        if (implicit_block_close)
            transition<Phase::Event::CloseBlock>();
        ObservationBatchCore observations;
        PAL_DECODE_TRY(item_kind, required_text(&final, "type"));
        if (item_kind == "function_call" && !response_incomplete_call(&final)) {
            PAL_DECODE_TRY(call, response_call(&final));
            auto call_id = call.call_id;
            PAL_DECODE_TRY(observed, draft.call_result(transfer::move(call)));
            PAL_DECODE_STATUS(observations.add_result(transfer::move(observed)));
            PAL_DECODE_TRY(committed, draft.commit_result(transfer::move(id), ItemKind::tool_call,
                                                          transfer::move(call_id)));
            PAL_DECODE_STATUS(observations.add_result(transfer::move(committed)));
        } else if (item_kind != "function_call") {
            PAL_DECODE_TRY(committed,
                           draft.commit_result(transfer::move(id),
                                               item_kind == "reasoning" ? ItemKind::reasoning
                                                                        : ItemKind::message,
                                               {}));
            PAL_DECODE_STATUS(observations.add_result(transfer::move(committed)));
        }
        items.push_back(transfer::move(final));
        active.reset();
        transition<Phase::Event::CloseItem>();
        return observations;
    }
    DecodeResult<ObservationBatchCore> feed_result(EndpointConfig const* config,
                                                   http::SseEvent const* frame) {
        using enum responses_wire::Kind;
        PAL_DECODE_REQUIRE(frame->data != "[DONE]", "responses stream lacks semantic terminal");
        PAL_DECODE_TRY(event, responses_wire::parse(frame->data));
        if (event.kind == keepalive) {
            PAL_DECODE_REQUIRE(frame->event.empty() || frame->event == "message" ||
                                   frame->event == event.name,
                               "SSE event identity mismatch");
            // The connection counter is not the stored response-event cursor.
            // No phase, replay, identity, usage or terminal observation is changed.
            return ObservationBatchCore(Activity{});
        }
        if (event.sequence) {
            PAL_DECODE_REQUIRE(!sequence || *event.sequence > *sequence,
                               "repeated responses event sequence");
            sequence.emplace(*event.sequence);
        }
        auto kind = event.kind;
        // Explicit cold variants retain the complete original provider detail or
        // the legacy bare terminal object. No retry on a refused typed parse.
        if (kind == bare) {
            PAL_DECODE_REQUIRE(!config->wire_policy ||
                                   !(*config->wire_policy)->requires_completed_event(),
                               "model requires a completed streaming event");
            PAL_DECODE_TRY(value, ir::parse_json(frame->data));
            if (present(&value, "error") ||
                (present(&value, "status") &&
                 (value.at("status") == "failed" || value.at("status") == "cancelled"))) {
                bool final = value.contains("output") || value.contains("content");
                return ObservationBatchCore(provider_failed(transfer::move(value), final));
            }
            observe_terminal_usage(&value, nullptr);
            PAL_DECODE_TRY(status, required_text(&value, "status"));
            PAL_DECODE_REQUIRE(status == "completed" || status == "incomplete",
                               "unsupported responses terminal status");
            PAL_DECODE_REQUIRE(status != "completed" ||
                                   !responses_evidence(&value, "incomplete_details"),
                               "contradictory response status");
            PAL_DECODE_TRY(
                result, settle_terminal(config, transfer::move(value), status == "incomplete", {}));
            return ObservationBatchCore(transfer::move(result));
        }
        PAL_DECODE_REQUIRE(frame->event.empty() || frame->event == "message" ||
                               frame->event == event.name,
                           "SSE event identity mismatch");
        auto provider_error = [this, frame, kind]() -> DecodeResult<ObservationBatchCore> {
            PAL_DECODE_TRY(value, ir::parse_json(frame->data));
            return ObservationBatchCore(provider_failed(
                transfer::move(value), kind == failed || kind == completed || kind == incomplete));
        };
        if (kind == error || kind == failed ||
            (kind == incomplete && config->wire_policy &&
             (*config->wire_policy)->requires_completed_event()))
            return provider_error();
        if (kind == queued) {
            PAL_DECODE_REQUIRE((phase.state() == Phase::State::Waiting ||
                                phase.state() == Phase::State::BetweenItems) &&
                                   items.empty(),
                               "responses queued after item activity");
            auto const* response = &event.payload;
            PAL_DECODE_REQUIRE(!responses_evidence(response, "output") &&
                                   present(response, "status") &&
                                   response->at("status") == "queued",
                               "invalid queued response");
            PAL_DECODE_STATUS(observe(response, false));
            PAL_DECODE_STATUS(observe_outer(&event.evidence, false));
            return ObservationBatchCore(Activity{{}, {}, evidence});
        }
        if (kind == created || kind == progress) {
            PAL_DECODE_REQUIRE((kind != created || phase.state() == Phase::State::Waiting) &&
                                   phase.state() != Phase::State::Settled,
                               "invalid response start");
            auto const* response = &event.payload;
            PAL_DECODE_STATUS(observe(response, false));
            PAL_DECODE_STATUS(observe_outer(&event.evidence, false));
            PAL_DECODE_REQUIRE(
                !responses_evidence(response, "output") &&
                    (!present(response, "status") || response->at("status") == "in_progress"),
                "unsupported response start");
            if (kind == created)
                transition<Phase::Event::Start>();
            else
                transition<Phase::Event::Progress>();
            return ObservationBatchCore(Activity{{}, {}, evidence});
        }
        if (kind == completed || kind == incomplete) {
            auto const* response = &event.payload;
            auto status = kind == completed ? "completed" : "incomplete";
            if (present(response, "error"))
                return provider_error();
            observe_terminal_usage(response, &event.evidence);
            PAL_DECODE_REQUIRE(!present(response, "status") || response->at("status") == status,
                               "responses terminal status mismatch");
            PAL_DECODE_REQUIRE(kind != completed ||
                                   !responses_evidence(response, "incomplete_details"),
                               "contradictory response status");
            std::optional<ObservationBatchCore> provisional;
            const bool explicit_length =
                kind == incomplete && present(response, "incomplete_details") &&
                response->at("incomplete_details").is_object() &&
                present(&response->at("incomplete_details"), "reason") &&
                response->at("incomplete_details").at("reason") == "max_output_tokens";
            if ((kind == completed || explicit_length) && active) {
                // A terminal snapshot can prove the last item closed even when a
                // separate output_item.done was omitted. Only admit the complete
                // observed item, never invent omitted tool arguments or new items.
                PAL_DECODE_REQUIRE(present(response, "output") &&
                                       response->at("output").is_array() &&
                                       response->at("output").size() == items.size() + 1,
                                   "responses terminal with unclosed item");
                auto const* final = &response->at("output").back();
                PAL_DECODE_STATUS(draft.identity_result(response));
                if (explicit_length && active->at("type") == "function_call")
                    PAL_DECODE_REQUIRE(response_incomplete_call(final),
                                       "responses length terminal lacks incomplete tool receipt");
                if (active->at("type") == "function_call" && !response_incomplete_call(final)) {
                    PAL_DECODE_REQUIRE(present(&*active, "arguments") &&
                                           !active->at("arguments").empty() &&
                                           present(final, "arguments"),
                                       "responses terminal lacks proven tool arguments");
                    PAL_DECODE_TRY(a, decode_arguments_result(&active->at("arguments")));
                    PAL_DECODE_TRY(b, decode_arguments_result(&final->at("arguments")));
                    PAL_DECODE_REQUIRE(equivalent_json(&a, &b),
                                       "responses terminal tool arguments changed");
                }
                PAL_DECODE_TRY(closed, close_item(config, *final));
                provisional.emplace(transfer::move(closed));
            }
            PAL_DECODE_TRY(result,
                           settle_terminal(config, std::exchange(event.payload, {}),
                                           kind == incomplete, std::exchange(event.evidence, {})));
            // Never publish a provisional commitment if terminal validation fails.
            if (!std::holds_alternative<Completed>(result))
                return ObservationBatchCore(transfer::move(result));
            if (!provisional)
                return ObservationBatchCore(transfer::move(result));
            PAL_DECODE_STATUS(provisional->add_result(transfer::move(result)));
            return *transfer::move(provisional);
        }
        PAL_DECODE_REQUIRE(phase.state() != Phase::State::Waiting &&
                               phase.state() != Phase::State::Settled,
                           "responses item event outside active response");
        if (event.evidence.is_object()) {
            PAL_DECODE_STATUS(observe_outer(&event.evidence, false));
            emit_evidence_ = true;
        }
        if (kind == item_added) {
            PAL_DECODE_REQUIRE(phase.state() == Phase::State::BetweenItems && !active &&
                                   std::uint64_t(event.output) == items.size(),
                               "invalid responses item start");
            active.emplace(std::exchange(event.payload, {}));
            auto observed = read_response_item(config, &draft, &*active, items.size(), false, true);
            if (std::holds_alternative<DecodeIssue>(observed)) {
                active.reset();
                return observed;
            }
            transition<Phase::Event::OpenItem>();
            return observed;
        }
        if (kind == content_added || kind == summary_added) {
            PAL_DECODE_STATUS(index_check(&event));
            bool summary = kind == summary_added;
            bool reasoning = active->at("type") == "reasoning";
            PAL_DECODE_REQUIRE(phase.state() == Phase::State::ItemOpen &&
                                   (reasoning || (!summary && active->at("type") == "message")),
                               "responses block type mismatch");
            auto index = summary ? event.summary : event.content;
            auto* content = &((*active)[summary ? "summary" : "content"]);
            if (content->is_null())
                wire_json::replace(content, ir::Json::array());
            PAL_DECODE_REQUIRE(std::uint64_t(index) == content->size(),
                               "invalid responses block start");
            PAL_DECODE_TRY(text,
                           response_block_text(&event.payload, reasoning, reasoning && !summary));
            PAL_DECODE_TRY(observed, reasoning ? draft.reason_result(transfer::move(text), false)
                                               : draft.append_result(transfer::move(text)));
            content->push_back(std::exchange(event.payload, {}));
            active_block_lane = summary ? BlockLane::summary : BlockLane::content;
            transition<Phase::Event::OpenBlock>();
            return ObservationBatchCore(transfer::move(observed));
        }
        if (kind == annotation_added) {
            PAL_DECODE_STATUS(block_check(&event, false, false));
            auto* part = &active->at("content").back();
            PAL_DECODE_REQUIRE(part->at("type") == "output_text",
                               "responses annotation outside output text");
            auto* annotations = &(*part)["annotations"];
            if (annotations->is_null())
                wire_json::replace(annotations, ir::Json::array());
            auto index = std::uint64_t(event.annotation_index);
            if (event.payload.is_null()) {
                PAL_DECODE_REQUIRE(index <= annotations->size(),
                                   "responses null annotation index out of range");
                return ObservationBatchCore(Activity{});
            }
            PAL_DECODE_STATUS(response_annotation(&event.payload));
            PAL_DECODE_REQUIRE(index == annotations->size(), "responses annotation index mismatch");
            annotations->push_back(std::exchange(event.payload, {}));
            return ObservationBatchCore(Activity{});
        }
        if (kind == text_delta || kind == summary_delta || kind == refusal_delta ||
            kind == reasoning_text_delta) {
            bool summary = kind == summary_delta;
            bool reasoning = summary || kind == reasoning_text_delta;
            PAL_DECODE_STATUS(block_check(&event, summary, reasoning));
            PAL_DECODE_REQUIRE(phase.state() == Phase::State::BlockOpen,
                               "responses text after block finish");
            auto* part = &((*active)[summary ? "summary" : "content"].back());
            auto refusal = kind == refusal_delta;
            PAL_DECODE_REQUIRE((part->at("type") == "refusal") == refusal,
                               "responses delta block type mismatch");
            if (!event.logprobs.is_null()) {
                PAL_DECODE_STATUS(response_logprobs(&event.logprobs));
                if (!event.logprobs.empty()) {
                    auto* list = &(*part)["logprobs"];
                    if (list->is_null())
                        wire_json::replace(list, ir::Json::array());
                    for (auto entry = event.logprobs.begin(); entry != event.logprobs.end();
                         ++entry)
                        list->push_back(std::exchange(*entry, {}));
                }
            }
            part->at(refusal ? "refusal" : "text").get_ref<std::string&>() += event.delta;
            PAL_DECODE_TRY(observed,
                           reasoning ? draft.reason_result(std::exchange(event.delta, {}), false)
                                     : draft.append_result(std::exchange(event.delta, {})));
            transition<Phase::Event::TextDelta>();
            return ObservationBatchCore(transfer::move(observed));
        }
        if (kind == text_done || kind == summary_done || kind == refusal_done ||
            kind == reasoning_text_done) {
            bool summary = kind == summary_done;
            bool reasoning = summary || kind == reasoning_text_done;
            PAL_DECODE_STATUS(block_check(&event, summary, reasoning));
            PAL_DECODE_REQUIRE(phase.state() == Phase::State::BlockOpen,
                               "responses repeated block finish");
            auto* part = &(active->at(summary ? "summary" : "content").back());
            auto refusal = kind == refusal_done;
            PAL_DECODE_REQUIRE((part->at("type") == "refusal") == refusal,
                               "responses done block type mismatch");
            PAL_DECODE_TRY(expected, response_block_text(part, reasoning, reasoning && !summary));
            PAL_DECODE_REQUIRE(expected == (refusal ? event.refusal : event.text),
                               "responses final block text mismatch");
            if (!event.logprobs.is_null()) {
                PAL_DECODE_STATUS(response_logprobs(&event.logprobs));
                PAL_DECODE_REQUIRE(
                    !present(part, "logprobs") ||
                        response_logprob_prefix(&part->at("logprobs"), &event.logprobs),
                    "responses final log probabilities mismatch");
                wire_json::put(part, "logprobs", std::exchange(event.logprobs, {}));
            }
            transition<Phase::Event::TextDone>();
            return ObservationBatchCore(Activity{});
        }
        if (kind == content_done || kind == summary_done_part) {
            PAL_DECODE_STATUS(index_check(&event));
            bool summary = kind == summary_done_part;
            bool reasoning = active->at("type") == "reasoning";
            PAL_DECODE_REQUIRE(!summary || reasoning, "responses block type mismatch");
            PAL_DECODE_STATUS(block_check(&event, summary, reasoning));
            auto* part = &((*active)[summary ? "summary" : "content"].back());
            PAL_DECODE_TRY(a, response_block_text(part, reasoning, reasoning && !summary));
            PAL_DECODE_TRY(b,
                           response_block_text(&event.payload, reasoning, reasoning && !summary));
            PAL_DECODE_REQUIRE(part->at("type") == event.payload.at("type") && a == b &&
                                   response_metadata_prefix(part, &event.payload),
                               "responses block content mismatch");
            wire_json::replace(part, std::exchange(event.payload, {}));
            transition<Phase::Event::CloseBlock>();
            return ObservationBatchCore(Activity{});
        }
        if (kind == arguments_delta || kind == arguments_done) {
            PAL_DECODE_STATUS(index_check(&event));
            PAL_DECODE_REQUIRE(phase.state() == Phase::State::ItemOpen &&
                                   active->at("type") == "function_call",
                               "responses tool arguments outside active call");
            auto* raw = &(*active)["arguments"];
            if (raw->is_null())
                wire_json::replace(raw, "");
            PAL_DECODE_REQUIRE(raw->is_string(), "mixed responses argument representations");
            auto* text = &raw->get_ref<std::string&>();
            if (kind == arguments_delta) {
                *text += event.delta;
                transition<Phase::Event::ArgumentDelta>();
            } else {
                if (!text->empty() && *text != event.arguments) {
                    PAL_DECODE_TRY(a, parse_arguments_result(*text));
                    PAL_DECODE_TRY(b, parse_arguments_result(event.arguments));
                    PAL_DECODE_REQUIRE(equivalent_json(&a, &b),
                                       "responses argument final mismatch");
                }
                text->assign(std::exchange(event.arguments, {}));
                transition<Phase::Event::ArgumentDone>();
            }
            return ObservationBatchCore(Activity{});
        }
        if (kind == item_done) {
            PAL_DECODE_STATUS(index_check(&event));
            return close_item(config, std::exchange(event.payload, {}));
        }
        return decode_error("unsupported responses event");
    }
    DecodeResult<Observation> decode_result(EndpointConfig const* config, ir::Json value) {
        observe_terminal_usage(&value, nullptr);
        PAL_DECODE_TRY(status, required_text(&value, "status"));
        PAL_DECODE_REQUIRE(status == "completed" || status == "incomplete",
                           "unsupported responses terminal status");
        PAL_DECODE_REQUIRE(status != "completed" ||
                               !responses_evidence(&value, "incomplete_details"),
                           "contradictory response status");
        return settle_terminal(config, transfer::move(value), status == "incomplete", {});
    }

  public:
    explicit ResponsesDecoder(std::string id) : draft(transfer::move(id)) {}
    bool terminal_output_proven() const noexcept {
        return terminal_output_proven_;
    }
    ObservationBatchCore feed(EndpointConfig const* config, http::SseEvent const* frame) {
        emit_evidence_ = false;
        auto result = feed_result(config, frame);
        if (auto* error = std::get_if<DecodeIssue>(&result))
            return ObservationBatchCore(
                failed(protocol_issue(error->kind, std::string(error->diagnostic))));
        auto batch = std::get<0>(transfer::move(result));
        if (emit_evidence_ && !evidence.empty() && !semantic_terminal(&batch.first))
            batch.prepend_evidence(evidence);
        return batch;
    }
    Observation finish(EndpointConfig const*) {
        return failed(
            ir_protocol_failure(semantic_error("responses stream missing semantic terminal")));
    }
    static Observation decode(EndpointConfig const* config, ir::Json value, std::string id) {
        ResponsesDecoder decoder(transfer::move(id));
        if (present(&value, "error") ||
            (present(&value, "status") &&
             (value.at("status") == "failed" || value.at("status") == "cancelled"))) {
            bool final = value.contains("output") || value.contains("content");
            return decoder.provider_failed(transfer::move(value), final);
        }
        auto result = decoder.decode_result(config, transfer::move(value));
        if (auto* error = std::get_if<DecodeIssue>(&result))
            return decoder.failed(protocol_issue(error->kind, std::string(error->diagnostic)));
        return std::get<Observation>(transfer::move(result));
    }
};
}
