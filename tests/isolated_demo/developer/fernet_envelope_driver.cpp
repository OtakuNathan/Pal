#include "fernet.hpp"
#include <iostream>
#include <iterator>
#if defined(__cpp_exceptions) || defined(__EXCEPTIONS)
#error Native envelope fixture requires exception-free compilation
#endif
namespace f = pal::native_v1::security::fernet;
constexpr auto fixture_key = "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=";
int main(int argc, char**) {
    if (argc == 1) {
        auto key = f::Key::from_encoded(fixture_key);
        if (!std::holds_alternative<f::Key>(key))
            return 1;
        auto& owner = std::get<f::Key>(key);
        auto token = owner.seal("fixture", 12345);
        if (!std::holds_alternative<std::string>(token))
            return 2;
        auto opened = owner.open(std::get<std::string>(token));
        if (!std::holds_alternative<std::string>(opened) ||
            std::get<std::string>(opened) != "fixture")
            return 3;
        auto tampered = std::move(std::get<std::string>(token));
        tampered[30] = tampered[30] == 'A' ? 'B' : 'A';
        auto invalid = owner.open(std::move(tampered));
        return std::holds_alternative<f::Failure>(invalid) &&
                       std::get<f::Failure>(invalid) == f::Failure::authentication
                   ? 0
                   : 4;
    }
    std::string mode, key_text;
    if (!std::getline(std::cin, mode) || !std::getline(std::cin, key_text))
        return 5;
    auto key = f::Key::from_encoded(std::move(key_text));
    if (auto* error = std::get_if<f::Failure>(&key)) {
        std::cout << "error:" << static_cast<int>(*error) << '\n';
        return 0;
    }
    std::string input(std::istreambuf_iterator<char>{std::cin}, {});
    auto& owner = std::get<f::Key>(key);
    auto result =
        mode == "seal" ? owner.seal(std::move(input), 1234567890) : owner.open(std::move(input));
    if (auto* error = std::get_if<f::Failure>(&result))
        std::cout << "error:" << static_cast<int>(*error) << '\n';
    else
        std::cout << "ok\n" << std::get<std::string>(result);
    return 0;
}
