#pragma once
#include "codec_values.hpp"
#include "responses_usage.hpp"
#include "responses_event_parser.hpp"
#define SM_DEF "responses_item_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::model::shapes {
#define RESP_REQUIRE(condition, diagnostic)                                                        \
    do {                                                                                           \
        if (!(condition))                                                                          \
            return semantic_error(diagnostic);                                                     \
    } while (false)
#define RESP_STATUS(expression)                                                                    \
    do {                                                                                           \
        if (auto error = (expression))                                                             \
            return *error;                                                                         \
    } while (false)
#define RESP_TRY(name, expression)                                                                 \
    auto name##_result = (expression);                                                             \
    if (auto* error = std::get_if<ir::Error>(&name##_result))                                      \
        return *error;                                                                             \
    auto name = std::move(std::get<0>(name##_result))

inline bool responses_evidence(ir::Json const& value, char const* name) {
    auto it = value.find(name);
    return it != value.end() && !it->is_null() && !it->empty();
}
inline ir::Status response_annotation(ir::Json const& annotation) {
    RESP_TRY(type, required_text(annotation, "type"));
    RESP_REQUIRE(official_wire::ResponsesAnnotation::match(type),
                 "unknown responses annotation type");
    return {};
}
inline ir::Status response_logprob(ir::Json const& value, bool top = false) {
    RESP_REQUIRE(value.is_object() && value.contains("token") && value.at("token").is_string() &&
                     value.contains("logprob") && value.at("logprob").is_number(),
                 "invalid responses log probability");
    if (value.contains("bytes")) {
        auto const& bytes = value.at("bytes");
        RESP_REQUIRE(bytes.is_array(), "invalid responses log probability bytes");
        for (auto const& byte : bytes)
            RESP_REQUIRE(byte.is_number_integer() && byte >= 0 && byte <= 255,
                         "invalid responses log probability byte");
    }
    if (value.contains("top_logprobs")) {
        RESP_REQUIRE(!top && value.at("top_logprobs").is_array(),
                     "invalid responses top log probabilities");
        for (auto const& entry : value.at("top_logprobs"))
            RESP_STATUS(response_logprob(entry, true));
    }
    return {};
}
inline ir::Status response_logprobs(ir::Json const& list) {
    RESP_REQUIRE(list.is_array(), "invalid responses log probabilities");
    for (auto const& entry : list)
        RESP_STATUS(response_logprob(entry));
    return {};
}
// Event ResponseLogProb and terminal LogProb differ: the final object can
// additionally carry token bytes. Compare observed evidence, never demand
// that the stream invented fields it did not contain.
inline bool response_logprob_matches(ir::Json const& left, ir::Json const& right) {
    if (!right.is_object())
        return false;
    for (auto field : {"token", "logprob", "bytes"})
        if (left.contains(field) && (!right.contains(field) || left.at(field) != right.at(field)))
            return false;
    if (left.contains("top_logprobs")) {
        if (!right.contains("top_logprobs") || !right.at("top_logprobs").is_array() ||
            left.at("top_logprobs").size() != right.at("top_logprobs").size())
            return false;
        for (std::size_t i = 0; i < left.at("top_logprobs").size(); ++i)
            if (!response_logprob_matches(left.at("top_logprobs")[i], right.at("top_logprobs")[i]))
                return false;
    }
    return true;
}
inline bool response_logprob_prefix(ir::Json const& left, ir::Json const& right) {
    if (!right.is_array() || right.size() < left.size())
        return false;
    for (std::size_t i = 0; i < left.size(); ++i)
        if (!response_logprob_matches(left[i], right[i]))
            return false;
    return true;
}
inline bool response_metadata_prefix(ir::Json const& left, ir::Json const& right) {
    for (auto name : {"annotations", "logprobs"}) {
        if (!present(left, name) || left.at(name).empty())
            continue;
        if (!present(right, name) || !right.at(name).is_array() ||
            right.at(name).size() < left.at(name).size())
            return false;
        if (std::string_view(name) == "logprobs") {
            if (!response_logprob_prefix(left.at(name), right.at(name)))
                return false;
        } else
            for (std::size_t i = 0; i < left.at(name).size(); ++i)
                if (left.at(name)[i] != right.at(name)[i])
                    return false;
    }
    return true;
}
inline ir::Result<std::string> response_block_text(ir::Json const& block, bool reasoning = false,
                                                   bool raw_reasoning = false) {
    RESP_TRY(type, required_text(block, "type"));
    if (!reasoning && type == "refusal") {
        RESP_STATUS(require_fields_result(block, {"type", "refusal"}));
        return required_text(block, "refusal");
    }
    RESP_REQUIRE(type == (raw_reasoning ? "reasoning_text"
                          : reasoning   ? "summary_text"
                                        : "output_text"),
                 "unsupported responses block");
    if (reasoning)
        RESP_STATUS(require_fields_result(block, {"type", "text"}));
    else {
        RESP_STATUS(require_fields_result(block, {"type", "text", "annotations", "logprobs"}));
        for (auto name : {"annotations", "logprobs"})
            RESP_REQUIRE(!present(block, name) || block.at(name).is_array(),
                         "invalid responses text metadata");
        if (present(block, "logprobs"))
            RESP_STATUS(response_logprobs(block.at("logprobs")));
        if (present(block, "annotations"))
            for (auto const& annotation : block.at("annotations"))
                RESP_STATUS(response_annotation(annotation));
    }
    return required_text(block, "text");
}
inline ir::Status response_header(ir::Json const& item, bool active = false) {
    RESP_REQUIRE(item.is_object(), "invalid responses item");
    RESP_REQUIRE(!present(item, "id") || item.at("id").is_string(), "invalid output item id");
    if (present(item, "status")) {
        auto const& status = item.at("status");
        RESP_REQUIRE(status == "completed" || status == "incomplete" ||
                         (active && status == "in_progress"),
                     "unsupported output item status");
    }
    return {};
}
// Validate the array in place; do not return a borrow of item storage.
inline ir::Status response_blocks(ir::Json const& item, bool reasoning, bool active = false) {
    RESP_STATUS(response_header(item, active));
    if (reasoning) {
        RESP_STATUS(require_fields_result(item, {"type", "id", "status", "summary", "content",
                                                 "encrypted_content", "namespace"}));
        RESP_REQUIRE(!present(item, "content") || item.at("content").is_array(),
                     "invalid raw reasoning content");
        RESP_REQUIRE(item.contains("type") && item.at("type") == "reasoning",
                     "invalid reasoning item");
        RESP_REQUIRE(!present(item, "encrypted_content") ||
                         item.at("encrypted_content").is_string(),
                     "invalid encrypted reasoning");
        if (!present(item, "summary"))
            return {};
    } else {
        RESP_STATUS(require_fields_result(
            item, {"type", "id", "role", "status", "content", "namespace", "phase"}));
        RESP_REQUIRE(!present(item, "phase") || item.at("phase") == "commentary" ||
                         item.at("phase") == "final_answer",
                     "invalid responses message phase");
        RESP_REQUIRE(item.contains("type") && item.at("type") == "message" &&
                         (!present(item, "role") || item.at("role") == "assistant"),
                     "unsupported responses message");
    }
    const char* key = reasoning ? "summary" : "content";
    RESP_REQUIRE(item.contains(key) && item.at(key).is_array(), "invalid responses content");
    return {};
}
inline ir::Status response_call_header(ir::Json const& item, bool active = false) {
    RESP_STATUS(response_header(item, active));
    RESP_STATUS(require_fields_result(item, {"type", "id", "status", "call_id", "name", "arguments",
                                             "namespace", "async", "caller"}));
    RESP_REQUIRE(!present(item, "async") ||
                     (item.at("async").is_boolean() && !item.at("async").get<bool>()),
                 "asynchronous responses tool call is outside the direct client profile");
    if (present(item, "caller")) {
        auto const& caller = item.at("caller");
        RESP_STATUS(require_fields_result(caller, {"type"}));
        RESP_REQUIRE(caller.contains("type") && caller.at("type") == "direct",
                     "responses tool caller has no direct client authority");
    }
    RESP_TRY(id, required_text(item, "call_id"));
    RESP_TRY(name, required_text(item, "name"));
    RESP_REQUIRE(item.contains("type") && item.at("type") == "function_call" && !blank(id) &&
                     !blank(name),
                 "invalid responses call");
    RESP_REQUIRE(!present(item, "arguments") || item.at("arguments").is_string() ||
                     item.at("arguments").is_object(),
                 "invalid responses argument representation");
    return {};
}
inline bool response_incomplete_call(ir::Json const& item) {
    return item.is_object() && item.contains("type") && item.at("type") == "function_call" &&
           item.contains("status") && item.at("status") == "incomplete";
}
inline ir::Result<ir::ToolCall> response_call(ir::Json const& item) {
    RESP_STATUS(response_call_header(item));
    RESP_REQUIRE(!response_incomplete_call(item),
                 "incomplete responses call has no execution authority");
    ir::Json args = ir::Json::object();
    if (present(item, "arguments")) {
        RESP_TRY(decoded, decode_arguments_result(item.at("arguments")));
        args = std::move(decoded);
    }
    return typed_call_result(item.at("call_id").get<std::string>(),
                             item.at("name").get<std::string>(), std::move(args));
}
inline ir::Result<std::string> response_item_id(SemanticDraftCore const& draft,
                                                ir::Json const& item, std::size_t index) {
    RESP_TRY(type, required_text(item, "type"));
    RESP_REQUIRE(!present(item, "id") || item.at("id").is_string(), "invalid output item id");
    if (type == "function_call" &&
        (!present(item, "id") || item.at("id").get_ref<std::string const&>().empty()))
        return required_text(item, "call_id");
    return item_identity_result(draft, item, index);
}
inline ir::Status validate_model_item(EndpointConfig const& config, ir::Json const& item) {
    if (config.wire_policy)
        return (*config.wire_policy)->validate_response_item(lease::access::make_ro(item));
    if (item.contains("namespace"))
        return semantic_error("unbound response item namespace");
    return {};
}
inline ir::Result<ObservationBatchCore> read_response_item(EndpointConfig const& config,
                                                           SemanticDraftCore& draft,
                                                           ir::Json const& item, std::size_t index,
                                                           bool commit = true, bool open = false) {
    RESP_STATUS(validate_model_item(config, item));
    RESP_TRY(type, required_text(item, "type"));
    ObservationBatchCore observations;
    ItemKind kind;
    std::optional<std::string> call_id;
    if (type == "function_call") {
        RESP_STATUS(response_call_header(item, open));
        kind = ItemKind::tool_call;
        if (!open) {
            RESP_TRY(call, response_call(item));
            call_id = call.call_id;
            RESP_TRY(value, draft.call_result(std::move(call)));
            RESP_STATUS(observations.add_result(std::move(value)));
        }
    } else if (type == "message" || type == "reasoning") {
        bool reasoning = type == "reasoning";
        kind = reasoning ? ItemKind::reasoning : ItemKind::message;
        RESP_STATUS(response_blocks(item, reasoning, open));
        for (auto key : {"summary", "content"}) {
            bool summary = std::string_view(key) == "summary";
            if ((summary && !reasoning) || !present(item, key))
                continue;
            for (auto const& block : item.at(key)) {
                RESP_TRY(text, response_block_text(block, reasoning, reasoning && !summary));
                RESP_TRY(value, reasoning ? draft.reason_result(std::move(text))
                                          : draft.append_result(std::move(text)));
                RESP_STATUS(observations.add_result(std::move(value)));
            }
        }
    } else
        return semantic_error(official_wire::ResponsesOutputItem::match(type)
                                  ? "documented responses item is outside the admitted profile"
                                  : "unknown responses output item");
    if (commit) {
        RESP_TRY(id, response_item_id(draft, item, index));
        RESP_TRY(value, draft.commit_result(std::move(id), kind, std::move(call_id)));
        RESP_STATUS(observations.add_result(std::move(value)));
    }
    return observations;
}
inline ir::Result<bool> same_response_content(EndpointConfig const& config, ir::Json const& left,
                                              ir::Json const& right, bool active = false) {
    RESP_STATUS(validate_model_item(config, left));
    RESP_STATUS(validate_model_item(config, right));
    RESP_TRY(kind, required_text(left, "type"));
    RESP_TRY(right_kind, required_text(right, "type"));
    if (kind != right_kind)
        return false;
    if (kind == "function_call") {
        RESP_STATUS(response_call_header(left, active));
        if (response_incomplete_call(right)) {
            // Partial function arguments may not be valid JSON. They have no
            // execution authority; validate identity and raw evidence only.
            RESP_STATUS(response_call_header(right));
            RESP_REQUIRE(present(right, "arguments"),
                         "incomplete responses call has no argument receipt");
            if (!active && !response_incomplete_call(left))
                return false;
            if (left.at("call_id") != right.at("call_id") || left.at("name") != right.at("name"))
                return false;
            return (active && (!present(left, "arguments") || left.at("arguments").empty())) ||
                   (present(left, "arguments") && left.at("arguments") == right.at("arguments"));
        }
        if (response_incomplete_call(left))
            return false;
        RESP_TRY(call, response_call(right));
        if (left.at("call_id") != call.call_id || left.at("name") != call.name)
            return false;
        if (active && (!present(left, "arguments") || left.at("arguments").empty() ||
                       (left.at("arguments").is_string() &&
                        left.at("arguments").get_ref<std::string const&>().empty())))
            return true;
        if (!present(left, "arguments"))
            return call.arguments.empty();
        if (left.at("arguments").is_string() && present(right, "arguments") &&
            right.at("arguments").is_string() && left.at("arguments") == right.at("arguments"))
            return true;
        RESP_TRY(args, decode_arguments_result(left.at("arguments")));
        return equivalent_json(args, call.arguments);
    }
    bool reasoning = kind == "reasoning";
    RESP_STATUS(response_blocks(left, reasoning, active));
    RESP_STATUS(response_blocks(right, reasoning));
    // The provider phase is optional replay evidence, not an executable item.
    // A later receipt may add the field, but cannot contradict an observed phase.
    if (!reasoning && present(left, "phase") && present(right, "phase") &&
        left.at("phase") != right.at("phase"))
        return false;
    for (auto key : {"summary", "content"}) {
        bool summary = std::string_view(key) == "summary";
        if (summary && !reasoning)
            continue;
        auto n = present(left, key) ? left.at(key).size() : 0,
             m = present(right, key) ? right.at(key).size() : 0;
        if (n != m)
            return false;
        for (std::size_t i = 0; i < n; ++i) {
            RESP_TRY(a, response_block_text(left.at(key)[i], reasoning, reasoning && !summary));
            RESP_TRY(b, response_block_text(right.at(key)[i], reasoning, reasoning && !summary));
            if (left.at(key)[i].at("type") != right.at(key)[i].at("type") || a != b ||
                !response_metadata_prefix(left.at(key)[i], right.at(key)[i]))
                return false;
        }
    }
    // Encrypted reasoning is an opaque receipt, not the item's identity
    // or visible content. Real provider traces replace it at both item-done
    // and terminal (even with equal ciphertext length). Keep the final
    // typed value while requiring exact identity and semantic text above.
    // A later omission must not silently discard already supplied reasoning.
    if (reasoning && present(left, "encrypted_content") &&
        !left.at("encrypted_content").get_ref<std::string const&>().empty() &&
        (!present(right, "encrypted_content") ||
         right.at("encrypted_content").get_ref<std::string const&>().empty()))
        return false;
    return true;
}
struct ResponsesItemMachine final : jacquard::ResponsesItemPhase::Machine<ResponsesItemMachine> {
    struct Rules {
        template <State F, Event E, State T>
        constexpr bool operator()(trans_t<F, E, T>, ResponsesItemMachine&) const noexcept {
            return true;
        }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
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
    ir::Status observe_evidence(ir::Json const& value, bool final, bool identity) {
        if (!value.is_object())
            return {};
        if (identity) {
            auto read = [&](char const* key, std::optional<std::string>& target) {
                auto found = value.find(key);
                if (found == value.end() || !found->is_string())
                    return;
                auto const& raw = found->get_ref<std::string const&>();
                auto first = raw.find_first_not_of(" \t\r\n\v\f");
                if (first != std::string::npos)
                    target = raw.substr(first, raw.find_last_not_of(" \t\r\n\v\f") - first + 1);
            };
            read("id", evidence.generation_id);
            read("model", evidence.returned_model);
            read("provider", evidence.actual_provider);
            read("service_tier", evidence.service_tier);
        }
        if (auto reasoning = value.find("reasoning");
            reasoning != value.end() && reasoning->is_object()) {
            if (auto mode = reasoning->find("context");
                mode != reasoning->end() && mode->is_string()) {
                auto const& raw = mode->get_ref<std::string const&>();
                auto first = raw.find_first_not_of(" \t\r\n\v\f");
                if (first != std::string::npos) {
                    evidence.reasoning_context =
                        raw.substr(first, raw.find_last_not_of(" \t\r\n\v\f") - first + 1);
                    RESP_STATUS(draft.reasoning_context_result(*evidence.reasoning_context));
                }
            }
        }
        if (auto transforms = value.find("input_transformations");
            transforms != value.end() && transforms->is_array() &&
            (final || !transforms->empty())) {
            std::vector<InputTransformation> safe;
            safe.reserve(transforms->size());
            for (auto const& item : *transforms) {
                if (!item.is_object())
                    continue;
                auto field = [&](char const* key) -> std::optional<std::string> {
                    auto found = item.find(key);
                    if (found == item.end() || !found->is_string())
                        return {};
                    return found->get<std::string>();
                };
                safe.push_back({field("id"), field("action"), field("reason"), field("type")});
            }
            evidence.input_transformations = std::move(safe);
        }
        if (final) {
            if (auto output = value.find("output"); output != value.end() && output->is_array()) {
                std::vector<std::string> ids;
                for (auto const& item : *output)
                    if (item.is_object() && present(item, "type") &&
                        item.at("type") == "reasoning" && present(item, "id") &&
                        item.at("id").is_string())
                        ids.push_back(item.at("id").get<std::string>());
                evidence.output_reasoning_ids = std::move(ids);
            }
        }
        if (auto diagnostics = value.find("prompt_cache_diagnostics");
            diagnostics != value.end() && diagnostics->is_object()) {
            ir::Json safe = ir::Json::object();
            for (auto key : {"type", "reason", "comparison_response_id"})
                if (auto found = diagnostics->find(key); found != diagnostics->end())
                    safe[key] = *found;
            for (auto key : {"comparison_reusable_tokens", "cache_missed_tokens"})
                if (auto found = diagnostics->find(key);
                    found != diagnostics->end() &&
                    (found->is_number_unsigned() ||
                     (found->is_number_integer() && found->get<std::int64_t>() >= 0)))
                    safe[key] = *found;
            evidence.cache_diagnostics = std::move(safe);
        }
        return {};
    }
    void observe_usage(ir::Json const& value, bool final) {
        if (auto found = value.find("usage"); found != value.end() && found->is_object()) {
            usage.observe(lease::access::make_ro(static_cast<ir::Json const&>(*found)), final);
            evidence.usage = usage.snapshot();
        }
    }
    ir::Status observe_reporting(ir::Json const& value, bool final, bool identity) {
        observe_usage(value, final);
        return observe_evidence(value, final, identity);
    }
    ir::Status observe(ir::Json const& value, bool final = false) {
        // Preserve counters even if semantic identity is refused. Never adopt
        // a foreign identity, and never fold the same usage observation twice.
        observe_usage(value, final);
        RESP_STATUS(draft.identity_result(value));
        return observe_evidence(value, final, true);
    }
    void observe_terminal_usage(ir::Json const& response, ir::Json const& outer = nullptr) {
        observe_usage(response, true);
        observe_usage(outer, true);
    }
    ir::Status observe_terminal_identity(ir::Json const& response, ir::Json const& outer) {
        RESP_STATUS(draft.identity_result(response));
        RESP_STATUS(observe_evidence(response, true, true));
        return outer.is_object() ? observe_evidence(outer, true, outer.contains("output"))
                                 : ir::Status{};
    }
    ir::Status observe_outer(ir::Json const& value, bool final) {
        if (!value.is_object())
            return {};
        return observe_reporting(value, final, value.contains("output"));
    }
    Failure failed(Failure failure) {
        failure.evidence = std::move(evidence);
        return failure;
    }
    Failure provider_failed(ir::Json value, bool final) {
        // Retain the original provider refusal even when its optional reporting
        // fields are malformed; observed facts never turn failure into success.
        if (auto nested = value.find("response"); nested != value.end() && nested->is_object()) {
            if (auto error = observe_reporting(*nested, final, true))
                return failed(ir_protocol_failure(*error));
        }
        if (auto error = observe_outer(value, final))
            return failed(ir_protocol_failure(*error));
        return failed(provider_failure(std::move(value)));
    }
    ir::Status index_check(responses_wire::Event const& event) const {
        RESP_REQUIRE(item_open() && active && std::uint64_t(event.output) == items.size(),
                     "responses event outside active item");
        RESP_REQUIRE(!event.item_id ||
                         (present(*active, "id") && active->at("id") == *event.item_id),
                     "responses event item identity mismatch");
        return {};
    }
    ir::Status block_check(responses_wire::Event const& event, bool summary, bool reasoning) const {
        RESP_STATUS(index_check(event));
        auto s = phase.state();
        RESP_REQUIRE(s == Phase::State::BlockOpen || s == Phase::State::BlockTextDone,
                     "responses event outside active block");
        RESP_REQUIRE(active->at("type") == (reasoning ? "reasoning" : "message") &&
                         active_block_lane == (summary ? BlockLane::summary : BlockLane::content),
                     "responses event outside active block");
        auto const& array = active->at(summary ? "summary" : "content");
        auto index = summary ? event.summary : event.content;
        RESP_REQUIRE(!array.empty() && std::uint64_t(index) == array.size() - 1,
                     "responses event outside active block");
        return {};
    }
    ir::Result<ir::ResponseRef> settle(EndpointConfig const& config, ir::Json const& response,
                                       ir::Finish finish, ir::Json const& outer = nullptr) {
        RESP_STATUS(observe_terminal_identity(response, outer));
        RESP_REQUIRE(!item_open() && !active &&
                         (phase.state() == Phase::State::Waiting ||
                          phase.state() == Phase::State::BetweenItems),
                     "responses terminal with unclosed item");
        if (present(response, "output")) {
            auto const& final = response.at("output");
            RESP_REQUIRE(final.is_array(), "invalid responses output");
            if (items.empty()) {
                for (auto const& item : final) {
                    if (response_incomplete_call(item)) {
                        RESP_REQUIRE(finish == ir::Finish::length ||
                                         finish == ir::Finish::content_filter,
                                     "incomplete response item in successful terminal");
                        RESP_STATUS(validate_model_item(config, item));
                        RESP_STATUS(response_call_header(item));
                        RESP_REQUIRE(present(item, "arguments"),
                                     "incomplete responses call has no argument receipt");
                    } else {
                        RESP_TRY(read, read_response_item(config, draft, item, items.size()));
                        (void)read;
                    }
                    items.push_back(item);
                }
            } else {
                RESP_REQUIRE(final.size() == items.size(),
                             "responses terminal output count mismatch");
                for (std::size_t i = 0; i < items.size(); ++i) {
                    RESP_TRY(a, response_item_id(draft, items[i], i));
                    RESP_TRY(b, response_item_id(draft, final[i], i));
                    RESP_REQUIRE(a == b, "responses item identity changed");
                    RESP_TRY(same, same_response_content(config, items[i], final[i]));
                    RESP_REQUIRE(same, "responses final item content mismatch");
                }
                items = final;
            }
        }
        if (finish == ir::Finish::stop)
            for (auto const& item : items)
                RESP_REQUIRE(!present(item, "status") || item.at("status") == "completed",
                             "incomplete response item in successful terminal");
        if (finish == ir::Finish::stop && draft.has_tools())
            finish = ir::Finish::tool_calls;
        RESP_STATUS(draft.mark_result(finish));
        std::optional<ir::Json> source;
        if (finish == ir::Finish::length || finish == ir::Finish::content_filter) {
            if (std::any_of(items.begin(), items.end(), response_incomplete_call)) {
                source = ir::Json{{"output", items}};
                items.erase(std::remove_if(items.begin(), items.end(), response_incomplete_call),
                            items.end());
            }
        }
        auto accounting = usage.snapshot();
        auto result = std::move(draft).seal_result(config, {{"output", std::move(items)}},
                                                   std::move(accounting), std::move(source));
        if (std::holds_alternative<ir::ResponseRef>(result)) {
            terminal_output_proven_ =
                (finish == ir::Finish::stop || finish == ir::Finish::tool_calls) &&
                present(response, "output") && response.at("output").is_array() &&
                !response.at("output").empty();
            transition<Phase::Event::Settle>();
        }
        return result;
    }
    // Only an explicit output-token limit establishes length-recovery authority.
    // Other documented incomplete reasons are terminal provider evidence, not
    // interchangeable with truncation. Missing reason is legal but ambiguous.
    ir::Result<Observation> settle_terminal(EndpointConfig const& config, ir::Json const& response,
                                            bool incomplete, ir::Json const& outer = nullptr) {
        auto finish = ir::Finish::stop;
        if (incomplete) {
            auto reason = std::string{};
            if (present(response, "incomplete_details")) {
                auto const& details = response.at("incomplete_details");
                RESP_REQUIRE(details.is_object(), "invalid responses incomplete details");
                if (details.contains("reason")) {
                    RESP_TRY(value, required_text(details, "reason"));
                    RESP_REQUIRE(official_wire::ResponsesIncompleteReason::match(value),
                                 "unknown responses incomplete reason");
                    reason = std::move(value);
                }
            }
            if (reason == "max_output_tokens")
                finish = ir::Finish::length;
            else if (reason == "content_filter")
                finish = ir::Finish::content_filter;
            else {
                RESP_STATUS(observe_terminal_identity(response, outer));
                return Observation(failed(provider_failure(response)));
            }
        }
        auto result = settle(config, response, finish, outer);
        return response_observation(std::move(result), ReplayProof::exact, std::move(evidence));
    }
    ir::Result<ObservationBatchCore> close_item(EndpointConfig const& config, ir::Json final) {
        RESP_REQUIRE(active && item_open(), "responses closure without active item");
        const bool implicit_block_close = phase.state() == Phase::State::BlockOpen ||
                                          phase.state() == Phase::State::BlockTextDone;
        RESP_REQUIRE(phase.state() == Phase::State::ItemOpen ||
                         phase.state() == Phase::State::ArgumentsDone || implicit_block_close,
                     "responses item closed before block");
        RESP_TRY(a, response_item_id(draft, *active, items.size()));
        RESP_TRY(id, response_item_id(draft, final, items.size()));
        RESP_REQUIRE(a == id, "responses item identity changed");
        if (phase.state() == Phase::State::ArgumentsDone && !response_incomplete_call(final)) {
            RESP_REQUIRE(present(final, "arguments"), "responses completed arguments missing");
            RESP_TRY(a_args, decode_arguments_result(active->at("arguments")));
            RESP_TRY(b_args, decode_arguments_result(final.at("arguments")));
            RESP_REQUIRE(equivalent_json(a_args, b_args), "responses completed arguments changed");
        }
        RESP_TRY(same, same_response_content(config, *active, final, true));
        RESP_REQUIRE(same, "responses item content mismatch");
        // The upstream SDK accepts the final item as authoritative closure
        // even when content_part.done is absent. Only an exact verified
        // final item can close the pending block through the existing
        // Jacquard CloseBlock transition; no speculative part is committed.
        if (implicit_block_close)
            transition<Phase::Event::CloseBlock>();
        ObservationBatchCore observations;
        RESP_TRY(item_kind, required_text(final, "type"));
        if (item_kind == "function_call" && !response_incomplete_call(final)) {
            RESP_TRY(call, response_call(final));
            auto call_id = call.call_id;
            RESP_TRY(observed, draft.call_result(std::move(call)));
            RESP_STATUS(observations.add_result(std::move(observed)));
            RESP_TRY(committed,
                     draft.commit_result(std::move(id), ItemKind::tool_call, std::move(call_id)));
            RESP_STATUS(observations.add_result(std::move(committed)));
        } else if (item_kind != "function_call") {
            RESP_TRY(committed, draft.commit_result(std::move(id), item_kind == "reasoning"
                                                                       ? ItemKind::reasoning
                                                                       : ItemKind::message));
            RESP_STATUS(observations.add_result(std::move(committed)));
        }
        items.push_back(std::move(final));
        active.reset();
        transition<Phase::Event::CloseItem>();
        return observations;
    }
    ir::Result<ObservationBatchCore> feed_result(EndpointConfig const& config,
                                                 http::SseEvent const& frame) {
        using enum responses_wire::Kind;
        RESP_REQUIRE(frame.data != "[DONE]", "responses stream lacks semantic terminal");
        RESP_TRY(event, responses_wire::parse(frame.data));
        if (event.kind == keepalive) {
            RESP_REQUIRE(frame.event.empty() || frame.event == "message" ||
                             frame.event == event.name,
                         "SSE event identity mismatch");
            // The connection counter is not the stored response-event cursor.
            // No phase, replay, identity, usage or terminal observation is changed.
            return ObservationBatchCore(Activity{});
        }
        if (event.sequence) {
            RESP_REQUIRE(!sequence || *event.sequence > *sequence,
                         "repeated responses event sequence");
            sequence = event.sequence;
        }
        auto kind = event.kind;
        // Explicit cold variants retain the complete original provider detail or
        // the legacy bare terminal object. No retry on a refused typed parse.
        if (kind == bare) {
            RESP_REQUIRE(!config.wire_policy || !(*config.wire_policy)->requires_completed_event(),
                         "model requires a completed streaming event");
            RESP_TRY(value, ir::parse_json(frame.data));
            if (present(value, "error") ||
                (present(value, "status") &&
                 (value.at("status") == "failed" || value.at("status") == "cancelled"))) {
                bool final = value.contains("output") || value.contains("content");
                return ObservationBatchCore(provider_failed(std::move(value), final));
            }
            observe_terminal_usage(value);
            RESP_TRY(status, required_text(value, "status"));
            RESP_REQUIRE(status == "completed" || status == "incomplete",
                         "unsupported responses terminal status");
            RESP_REQUIRE(status != "completed" || !responses_evidence(value, "incomplete_details"),
                         "contradictory response status");
            RESP_TRY(result, settle_terminal(config, value, status == "incomplete"));
            return ObservationBatchCore(std::move(result));
        }
        RESP_REQUIRE(frame.event.empty() || frame.event == "message" || frame.event == event.name,
                     "SSE event identity mismatch");
        auto provider_error = [&]() -> ir::Result<ObservationBatchCore> {
            RESP_TRY(value, ir::parse_json(frame.data));
            return ObservationBatchCore(provider_failed(
                std::move(value), kind == failed || kind == completed || kind == incomplete));
        };
        if (kind == error || kind == failed ||
            (kind == incomplete && config.wire_policy &&
             (*config.wire_policy)->requires_completed_event()))
            return provider_error();
        if (kind == queued) {
            RESP_REQUIRE((phase.state() == Phase::State::Waiting ||
                          phase.state() == Phase::State::BetweenItems) &&
                             items.empty(),
                         "responses queued after item activity");
            auto const& response = event.payload;
            RESP_REQUIRE(!responses_evidence(response, "output") && present(response, "status") &&
                             response.at("status") == "queued",
                         "invalid queued response");
            RESP_STATUS(observe(response));
            RESP_STATUS(observe_outer(event.evidence, false));
            return ObservationBatchCore(Activity{{}, {}, evidence});
        }
        if (kind == created || kind == progress) {
            RESP_REQUIRE((kind != created || phase.state() == Phase::State::Waiting) &&
                             phase.state() != Phase::State::Settled,
                         "invalid response start");
            auto const& response = event.payload;
            RESP_STATUS(observe(response));
            RESP_STATUS(observe_outer(event.evidence, false));
            RESP_REQUIRE(
                !responses_evidence(response, "output") &&
                    (!present(response, "status") || response.at("status") == "in_progress"),
                "unsupported response start");
            if (kind == created)
                transition<Phase::Event::Start>();
            else
                transition<Phase::Event::Progress>();
            return ObservationBatchCore(Activity{{}, {}, evidence});
        }
        if (kind == completed || kind == incomplete) {
            auto const& response = event.payload;
            auto status = kind == completed ? "completed" : "incomplete";
            if (present(response, "error"))
                return provider_error();
            observe_terminal_usage(response, event.evidence);
            RESP_REQUIRE(!present(response, "status") || response.at("status") == status,
                         "responses terminal status mismatch");
            RESP_REQUIRE(kind != completed || !responses_evidence(response, "incomplete_details"),
                         "contradictory response status");
            ObservationBatchCore observations;
            const bool explicit_length =
                kind == incomplete && present(response, "incomplete_details") &&
                response.at("incomplete_details").is_object() &&
                present(response.at("incomplete_details"), "reason") &&
                response.at("incomplete_details").at("reason") == "max_output_tokens";
            if ((kind == completed || explicit_length) && active) {
                // A terminal snapshot can prove the last item closed even when a
                // separate output_item.done was omitted. Only admit the complete
                // observed item, never invent omitted tool arguments or new items.
                RESP_REQUIRE(present(response, "output") && response.at("output").is_array() &&
                                 response.at("output").size() == items.size() + 1,
                             "responses terminal with unclosed item");
                auto const& final = response.at("output").back();
                RESP_STATUS(draft.identity_result(response));
                if (explicit_length && active->at("type") == "function_call")
                    RESP_REQUIRE(response_incomplete_call(final),
                                 "responses length terminal lacks incomplete tool receipt");
                if (active->at("type") == "function_call" && !response_incomplete_call(final)) {
                    RESP_REQUIRE(present(*active, "arguments") &&
                                     !active->at("arguments").empty() &&
                                     present(final, "arguments"),
                                 "responses terminal lacks proven tool arguments");
                    RESP_TRY(a, decode_arguments_result(active->at("arguments")));
                    RESP_TRY(b, decode_arguments_result(final.at("arguments")));
                    RESP_REQUIRE(equivalent_json(a, b),
                                 "responses terminal tool arguments changed");
                }
                RESP_TRY(closed, close_item(config, final));
                observations = std::move(closed);
            }
            RESP_TRY(result, settle_terminal(config, response, kind == incomplete, event.evidence));
            // Never publish a provisional commitment if terminal validation fails.
            if (!std::holds_alternative<Completed>(result))
                return ObservationBatchCore(std::move(result));
            RESP_STATUS(observations.add_result(std::move(result)));
            return observations;
        }
        RESP_REQUIRE(phase.state() != Phase::State::Waiting &&
                         phase.state() != Phase::State::Settled,
                     "responses item event outside active response");
        if (event.evidence.is_object()) {
            RESP_STATUS(observe_outer(event.evidence, false));
            emit_evidence_ = true;
        }
        if (kind == item_added) {
            RESP_REQUIRE(phase.state() == Phase::State::BetweenItems && !active &&
                             std::uint64_t(event.output) == items.size(),
                         "invalid responses item start");
            RESP_TRY(observed,
                     read_response_item(config, draft, event.payload, items.size(), false, true));
            active = std::move(event.payload);
            transition<Phase::Event::OpenItem>();
            return observed;
        }
        if (kind == content_added || kind == summary_added) {
            RESP_STATUS(index_check(event));
            bool summary = kind == summary_added;
            bool reasoning = active->at("type") == "reasoning";
            RESP_REQUIRE(phase.state() == Phase::State::ItemOpen &&
                             (reasoning || (!summary && active->at("type") == "message")),
                         "responses block type mismatch");
            auto index = summary ? event.summary : event.content;
            auto& content = (*active)[summary ? "summary" : "content"];
            if (content.is_null())
                content = ir::Json::array();
            RESP_REQUIRE(std::uint64_t(index) == content.size(), "invalid responses block start");
            RESP_TRY(text, response_block_text(event.payload, reasoning, reasoning && !summary));
            RESP_TRY(observed, reasoning ? draft.reason_result(std::move(text))
                                         : draft.append_result(std::move(text)));
            content.push_back(std::move(event.payload));
            active_block_lane = summary ? BlockLane::summary : BlockLane::content;
            transition<Phase::Event::OpenBlock>();
            return ObservationBatchCore(std::move(observed));
        }
        if (kind == annotation_added) {
            RESP_STATUS(block_check(event, false, false));
            auto& part = active->at("content").back();
            RESP_REQUIRE(part.at("type") == "output_text",
                         "responses annotation outside output text");
            auto& annotations = part["annotations"];
            if (annotations.is_null())
                annotations = ir::Json::array();
            auto index = std::uint64_t(event.annotation_index);
            if (event.payload.is_null()) {
                RESP_REQUIRE(index <= annotations.size(),
                             "responses null annotation index out of range");
                return ObservationBatchCore(Activity{});
            }
            RESP_STATUS(response_annotation(event.payload));
            RESP_REQUIRE(index == annotations.size(), "responses annotation index mismatch");
            annotations.push_back(std::move(event.payload));
            return ObservationBatchCore(Activity{});
        }
        if (kind == text_delta || kind == summary_delta || kind == refusal_delta ||
            kind == reasoning_text_delta) {
            bool summary = kind == summary_delta;
            bool reasoning = summary || kind == reasoning_text_delta;
            RESP_STATUS(block_check(event, summary, reasoning));
            RESP_REQUIRE(phase.state() == Phase::State::BlockOpen,
                         "responses text after block finish");
            auto& part = (*active)[summary ? "summary" : "content"].back();
            auto refusal = kind == refusal_delta;
            RESP_REQUIRE((part.at("type") == "refusal") == refusal,
                         "responses delta block type mismatch");
            if (!event.logprobs.is_null()) {
                RESP_STATUS(response_logprobs(event.logprobs));
                if (!event.logprobs.empty()) {
                    auto& list = part["logprobs"];
                    if (list.is_null())
                        list = ir::Json::array();
                    for (auto& entry : event.logprobs)
                        list.push_back(std::move(entry));
                }
            }
            part.at(refusal ? "refusal" : "text").get_ref<std::string&>() += event.delta;
            RESP_TRY(observed, reasoning ? draft.reason_result(std::move(event.delta))
                                         : draft.append_result(std::move(event.delta)));
            transition<Phase::Event::TextDelta>();
            return ObservationBatchCore(std::move(observed));
        }
        if (kind == text_done || kind == summary_done || kind == refusal_done ||
            kind == reasoning_text_done) {
            bool summary = kind == summary_done;
            bool reasoning = summary || kind == reasoning_text_done;
            RESP_STATUS(block_check(event, summary, reasoning));
            RESP_REQUIRE(phase.state() == Phase::State::BlockOpen,
                         "responses repeated block finish");
            auto& part = active->at(summary ? "summary" : "content").back();
            auto refusal = kind == refusal_done;
            RESP_REQUIRE((part.at("type") == "refusal") == refusal,
                         "responses done block type mismatch");
            RESP_TRY(expected, response_block_text(part, reasoning, reasoning && !summary));
            RESP_REQUIRE(expected == (refusal ? event.refusal : event.text),
                         "responses final block text mismatch");
            if (!event.logprobs.is_null()) {
                RESP_STATUS(response_logprobs(event.logprobs));
                RESP_REQUIRE(!present(part, "logprobs") ||
                                 response_logprob_prefix(part.at("logprobs"), event.logprobs),
                             "responses final log probabilities mismatch");
                part["logprobs"] = std::move(event.logprobs);
            }
            transition<Phase::Event::TextDone>();
            return ObservationBatchCore(Activity{});
        }
        if (kind == content_done || kind == summary_done_part) {
            RESP_STATUS(index_check(event));
            bool summary = kind == summary_done_part;
            bool reasoning = active->at("type") == "reasoning";
            RESP_REQUIRE(!summary || reasoning, "responses block type mismatch");
            RESP_STATUS(block_check(event, summary, reasoning));
            auto& part = (*active)[summary ? "summary" : "content"].back();
            RESP_TRY(a, response_block_text(part, reasoning, reasoning && !summary));
            RESP_TRY(b, response_block_text(event.payload, reasoning, reasoning && !summary));
            RESP_REQUIRE(part.at("type") == event.payload.at("type") && a == b &&
                             response_metadata_prefix(part, event.payload),
                         "responses block content mismatch");
            part = std::move(event.payload);
            transition<Phase::Event::CloseBlock>();
            return ObservationBatchCore(Activity{});
        }
        if (kind == arguments_delta || kind == arguments_done) {
            RESP_STATUS(index_check(event));
            RESP_REQUIRE(phase.state() == Phase::State::ItemOpen &&
                             active->at("type") == "function_call",
                         "responses tool arguments outside active call");
            auto& raw = (*active)["arguments"];
            if (raw.is_null())
                raw = "";
            RESP_REQUIRE(raw.is_string(), "mixed responses argument representations");
            auto& text = raw.get_ref<std::string&>();
            if (kind == arguments_delta) {
                text += event.delta;
                transition<Phase::Event::ArgumentDelta>();
            } else {
                if (!text.empty() && text != event.arguments) {
                    RESP_TRY(a, parse_arguments_result(text));
                    RESP_TRY(b, parse_arguments_result(event.arguments));
                    RESP_REQUIRE(equivalent_json(a, b), "responses argument final mismatch");
                }
                text = std::move(event.arguments);
                transition<Phase::Event::ArgumentDone>();
            }
            return ObservationBatchCore(Activity{});
        }
        if (kind == item_done) {
            RESP_STATUS(index_check(event));
            return close_item(config, std::move(event.payload));
        }
        return semantic_error("unsupported responses event");
    }
    ir::Result<Observation> decode_result(EndpointConfig const& config, ir::Json value) {
        observe_terminal_usage(value);
        RESP_TRY(status, required_text(value, "status"));
        RESP_REQUIRE(status == "completed" || status == "incomplete",
                     "unsupported responses terminal status");
        RESP_REQUIRE(status != "completed" || !responses_evidence(value, "incomplete_details"),
                     "contradictory response status");
        return settle_terminal(config, value, status == "incomplete");
    }

  public:
    explicit ResponsesDecoder(std::string id) : draft(std::move(id)) {}
    bool terminal_output_proven() const noexcept {
        return terminal_output_proven_;
    }
    ObservationBatchCore feed(EndpointConfig const& config, http::SseEvent const& frame) {
        emit_evidence_ = false;
        auto result = feed_result(config, frame);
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
    Observation finish(EndpointConfig const&) && {
        return failed(
            ir_protocol_failure(semantic_error("responses stream missing semantic terminal")));
    }
    static Observation decode(EndpointConfig const& config, ir::Json value, std::string id) {
        ResponsesDecoder decoder(std::move(id));
        if (present(value, "error") ||
            (present(value, "status") &&
             (value.at("status") == "failed" || value.at("status") == "cancelled"))) {
            bool final = value.contains("output") || value.contains("content");
            return decoder.provider_failed(std::move(value), final);
        }
        auto result = decoder.decode_result(config, std::move(value));
        if (auto* error = std::get_if<ir::Error>(&result))
            return decoder.failed(ir_protocol_failure(*error));
        return std::move(std::get<Observation>(result));
    }
};
#undef RESP_REQUIRE
#undef RESP_STATUS
#undef RESP_TRY
}
