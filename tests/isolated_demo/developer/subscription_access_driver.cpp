#include "access_policy.hpp"
#include <iostream>
#include <iterator>
#if defined(__cpp_exceptions) || defined(__EXCEPTIONS)
#error The subscription policy test must compile without exceptions
#endif
namespace s = pal::native_v1::model::subscription;
namespace ir = pal::native_v1::ir;
static ir::Json decision(s::AccessDecision value) {
    if (auto* error = std::get_if<s::AccessError>(&value))
        return {{"error", error->code}};
    if (auto* granted = std::get_if<s::AccessGranted>(&value))
        return {{"token", std::move(granted->token)}};
    return {{"refresh", true}};
}
int main() {
    std::string body(std::istreambuf_iterator<char>{std::cin}, {});
    auto parsed = ir::parse_json(body);
    if (!std::holds_alternative<ir::Json>(parsed))
        return 1;
    auto input = std::move(std::get<ir::Json>(parsed));
    if (!input.is_object() || !input.contains("op") || !input["op"].is_string())
        return 2;
    auto op = input["op"].get<std::string>();
    ir::Json result;
    if (op == "terminal")
        result = s::terminal_refresh(input.at("code").get<std::string>());
    else {
        auto record = std::move(input["record"]);
        auto account = input.value("account", std::string("client"));
        auto now = input.value("now", 1000.);
        auto ro = lease::access::make_ro(static_cast<ir::Json const&>(record));
        if (op == "assess")
            result = decision(s::assess(ro, account, now, input.value("allow_paused", false)));
        else if (op == "form") {
            auto form = s::refresh_body(ro);
            if (auto* error = std::get_if<s::AccessError>(&form))
                result = {{"error", error->code}};
            else
                result = {{"form", std::move(std::get<std::string>(form))}};
        } else if (op == "clear")
            result = s::clear_tokens(std::move(record));
        else if (op == "pause")
            result = s::change_pause(std::move(record), input.value("paused", true));
        else if (op == "tokens") {
            auto applied = s::apply_tokens(std::move(record), std::move(input["tokens"]), now);
            if (auto* error = std::get_if<s::AccessError>(&applied))
                result = {{"error", error->code}};
            else {
                auto value = std::move(std::get<ir::Json>(applied));
                result = {
                    {"record", value},
                    {"decision",
                     decision(s::assess(lease::access::make_ro(static_cast<ir::Json const&>(value)),
                                        account, now, input.value("allow_paused", false), false))}};
            }
        } else
            return 3;
    }
    std::cout << result.dump() << '\n';
    return 0;
}
