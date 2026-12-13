#pragma once
#include "command_lexer.hpp"

namespace pal::native_v1::control {
// Provider-neutral input facts from the existing human ingress path.
// The parser never observes model tools, callbacks or credentials.
struct HumanCommandInput {
    std::string event_kind, source_kind, name, text, raw_text;
    bool argv_present = false;
    std::vector<std::string> arguments;
};
inline CommandLexeme lex_human_event(HumanCommandInput input) {
    if (input.event_kind != "slash_command" || input.source_kind != "channel")
        return {};
    input.name = trim(std::move(input.name));
    if (input.argv_present && !input.name.empty()) {
        auto parsed = explicit_command({input.name, std::move(input.arguments), {}});
        if (!input.text.empty())
            parsed.raw = trim(std::move(input.text));
        else if (!input.raw_text.empty())
            parsed.raw = trim(std::move(input.raw_text));
        else {
            parsed.raw = "/" + input.name;
            for (auto& arg : parsed.arguments) {
                parsed.raw += ' ';
                parsed.raw += arg;
            }
        }
        return parsed;
    }
    return lex_command(input.text.empty() ? std::move(input.name) : std::move(input.text));
}
// Generic human-button grammar. Classification and payload shaping are
// value operations; existing authenticated channel admission and registered
// parser/action ownership are not part of this contract.
enum class InteractionKind : unsigned { unknown, command, dispatch };
struct InteractionKey {
    InteractionKind kind;
    std::string key;
};
inline InteractionKey lex_interaction_key(std::string key) {
    key = trim(std::move(key));
    auto kind = key == "control.command.run"       ? InteractionKind::command
                : key == "control.action.dispatch" ? InteractionKind::dispatch
                                                   : InteractionKind::unknown;
    return {kind, std::move(key)};
}
struct InteractionDispatchInput {
    std::string action, scope, target, notes;
    bool confirmation = false, nested = false;
    // Only argument names cross the grammar boundary. The language edge
    // retains all actual argument values (including arbitrary-width scalars).
    std::vector<std::string> names;
};
struct InteractionDispatch {
    bool accepted = false;
    std::string action, scope, target, notes;
    bool confirmation = false, nested = false;
    std::vector<std::size_t> retained;
};
inline InteractionDispatch decode_interaction_dispatch(InteractionDispatchInput value) {
    value.action = trim(std::move(value.action));
    value.scope = value.scope.empty() ? "control" : trim(std::move(value.scope));
    if (value.action.empty() || value.scope.empty())
        return {};
    InteractionDispatch out{true,
                            std::move(value.action),
                            std::move(value.scope),
                            std::move(value.target),
                            std::move(value.notes),
                            value.confirmation,
                            value.nested};
    if (!value.nested) {
        out.retained.reserve(value.names.size());
        for (std::size_t i = 0; i < value.names.size(); ++i) {
            auto const& name = value.names[i];
            if (name != "action_kind" && name != "target_scope" && name != "target_id" &&
                name != "requires_user_confirmation" && name != "notes")
                out.retained.push_back(i);
        }
    }
    return out;
}
}
