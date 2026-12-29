#pragma once
#include "pal_native/prompt_ir.hpp"
#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace pal::native_v1::history {
namespace visibility {
namespace ir = ::pal::native_v1::ir;
enum class Code { ok, invalid_context };
struct MessagePosition {
    std::string id;
    std::size_t position;
};
struct ResultPosition {
    std::string call, message;
};
struct Coverage {
    std::string name_space, key, proof;
};
struct NamedPosition {
    std::string name;
    std::size_t position;
};
struct Facts {
    Code code = Code::ok;
    std::vector<MessagePosition> messages{};
    std::vector<ResultPosition> results{};
    std::vector<Coverage> coverage{};
    std::vector<NamedPosition> tool_names{};
    std::vector<NamedPosition> history_facts{};
};
inline bool truthy(ir::Json const* value) noexcept {
    if (value->is_null())
        return false;
    if (value->is_boolean())
        return value->get<bool>();
    if (value->is_number())
        return value->get<double>() != 0;
    if (value->is_string())
        return !value->get_ptr<const std::string*>()->empty();
    return !value->empty();
}
inline bool authored(ir::Message const* message) noexcept {
    return message->owner.context.truthy(ir::ContextField::authored);
}
inline bool visible(ir::Message const* message, bool settled,
                    std::set<std::string, std::less<>> const* excluded) noexcept {
    if (message->semantic_kind == "runtime_context_summary" ||
        excluded->contains(message->message_id))
        return false;
    if (message->semantic_kind == "pal_prompt_context" && authored(message)) {
        auto key = message->owner.context.text(ir::ContextField::key);
        if (key &&
            *key == "reference:memory.prompt.default:memory_current_summary:Conversation summary")
            return false;
        if (settled && message->role == ir::Role::developer &&
            message->instruction_scope != ir::Scope::next_user_message)
            return false;
    }
    return true;
}
// The caller visits owner-local visible base/draft storage synchronously. No
// owning IR is flattened; only identifiers and authored coverage cross out.
template <class Visit> Facts index(ir::Json const* metadata, bool settled, Visit visit) {
    Facts result;
    std::set<std::string, std::less<>> excluded;
    if (auto state = metadata->find("prompt_context_state"); state != metadata->end()) {
        if (!state->is_object())
            return {Code::invalid_context};
        if (auto values = state->find("excluded"); values != state->end()) {
            if (!values->is_array())
                return {Code::invalid_context};
            for (auto value = (*values).cbegin(); value != (*values).cend(); ++value) {
                if (!value->is_string())
                    return {Code::invalid_context};
                excluded.emplace(value->get_ref<std::string const&>());
            }
        }
    }
    visit([result = &result, excluded = &excluded, settled](ir::Message const* message,
                                                            std::size_t position) {
        if (!visible(message, settled, excluded))
            return;
        result->messages.push_back({message->message_id, position});
        if (auto fact = message->owner.context.text(ir::ContextField::history_fact))
            result->history_facts.push_back({std::string(*fact), position});
        for (auto part = message->parts.cbegin(); part != message->parts.cend(); ++part) {
            if (auto* item = std::get_if<ir::ToolResult>(&*part)) {
                result->results.push_back({item->call_id, message->message_id});
                result->tool_names.push_back({item->name, position});
            } else if (auto* call = std::get_if<ir::ToolCall>(&*part)) {
                result->tool_names.push_back({call->name, position});
            }
        }
    });
    if (auto coverage = metadata->find("observation_coverage"); coverage != metadata->end()) {
        if (!coverage->is_object())
            return {Code::invalid_context};
        for (auto owner = coverage->begin(); owner != coverage->end(); ++owner) {
            if (!owner->is_object())
                return {Code::invalid_context};
            auto states = owner->find("states");
            if (states == owner->end())
                continue;
            if (!states->is_object())
                return {Code::invalid_context};
            for (auto proof = states->begin(); proof != states->end(); ++proof) {
                if (!proof->is_object())
                    return {Code::invalid_context};
                result.coverage.push_back({owner.key(), proof.key(), proof->dump()});
            }
        }
    }
    return result;
}
enum class RoundCode { safe, missing_active, in_progress, incomplete, unpaired };
struct RoundSafety {
    RoundCode code = RoundCode::safe;
    std::vector<std::string> unpaired;
};
template <class Visit> RoundSafety round_safety(Visit visit) {
    RoundSafety result;
    std::set<std::string_view, std::less<>> calls, results;
    visit([result = &result, calls = &calls, results = &results](ir::Message const* message,
                                                                 std::size_t) {
        if (result->code != RoundCode::safe)
            return;
        if (message->state == ir::State::in_progress) {
            result->code = RoundCode::in_progress;
            return;
        }
        if (message->state == ir::State::incomplete) {
            result->code = RoundCode::incomplete;
            return;
        }
        for (auto part = message->parts.cbegin(); part != message->parts.cend(); ++part) {
            if (auto* item = std::get_if<ir::ToolCall>(&*part))
                calls->insert(item->call_id);
            else if (auto* item = std::get_if<ir::ToolResult>(&*part))
                results->insert(item->call_id);
        }
    });
    if (result.code != RoundCode::safe)
        return result;
    for (auto call : calls)
        if (!results.contains(call))
            result.unpaired.emplace_back(call);
    for (auto value : results)
        if (!calls.contains(value))
            result.unpaired.emplace_back(value);
    if (!result.unpaired.empty()) {
        std::sort(result.unpaired.begin(), result.unpaired.end());
        result.code = RoundCode::unpaired;
    }
    return result;
}
}
}
