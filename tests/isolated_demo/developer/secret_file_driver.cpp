#include "secret_file.hpp"
#include <iostream>
#include <iterator>
#if defined(__cpp_exceptions) || defined(__EXCEPTIONS)
#error Native secret file fixture requires exception-free compilation
#endif
namespace s = pal::native_v1::security;
static int error(s::StoreFailure failure) {
    std::cout << "error:" << static_cast<int>(failure.code) << '\n';
    return 0;
}
static int selftest() {
    char root[] = "/tmp/pal-native-secret-fixture.XXXXXX";
    if (!::mkdtemp(root))
        return 5;
    auto keys = s::SecretKeys::build("AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=");
    if (!std::holds_alternative<s::SecretKeys>(keys))
        return 6;
    auto access =
        lease::access::make_ro(static_cast<s::SecretKeys const&>(std::get<s::SecretKeys>(keys)));
    int result = 0;
    auto first = s::SecretFileTransaction::begin(root, access, 12345);
    if (!std::holds_alternative<s::SecretFileTransaction>(first))
        result = 7;
    else if (s::SecretFileTransaction::set(std::move(std::get<s::SecretFileTransaction>(first)),
                                           {"fixture", "record"}, "synthetic", access, 12345))
        result = 8;
    if (!result) {
        auto again = s::SecretFileTransaction::begin(root, access, 12345);
        if (!std::holds_alternative<s::SecretFileTransaction>(again))
            result = 9;
        else {
            auto value =
                std::get<s::SecretFileTransaction>(again).get({"fixture", "record"}, access);
            if (!std::holds_alternative<std::string>(value) ||
                std::get<std::string>(value) != "synthetic")
                result = 10;
        }
    }
    (void)::unlink((std::string(root) + "/secrets.json").c_str());
    (void)::unlink((std::string(root) + "/secrets.json.lock").c_str());
    (void)::rmdir(root);
    return result;
}
int main(int argc, char** argv) {
    if (argc == 1)
        return selftest();
    if (argc != 2)
        return 1;
    std::string mode, key, legacy, service, account;
    if (!std::getline(std::cin, mode) || !std::getline(std::cin, key) ||
        !std::getline(std::cin, legacy) || !std::getline(std::cin, service) ||
        !std::getline(std::cin, account))
        return 2;
    auto keys =
        mode == "derive_get"
            ? s::SecretKeys::derive({argv[1], std::move(key), std::move(legacy)})
            : s::SecretKeys::build(std::move(key),
                                   legacy.empty() ? std::nullopt
                                                  : std::optional<std::string>(std::move(legacy)));
    if (mode == "derive_get")
        mode = "get";
    if (auto* failure = std::get_if<s::StoreFailure>(&keys))
        return error(*failure);
    s::KeyAccess access =
        lease::access::make_ro(static_cast<s::SecretKeys const&>(std::get<s::SecretKeys>(keys)));
    auto begun = s::SecretFileTransaction::begin(argv[1], access, 12345678);
    if (auto* failure = std::get_if<s::StoreFailure>(&begun))
        return error(*failure);
    auto tx = std::move(std::get<s::SecretFileTransaction>(begun));
    if (mode == "hold") {
        std::cout << "ready\n" << std::flush;
        if (std::cin.get() == EOF)
            return 3;
    } else if (mode == "set") {
        std::string input(std::istreambuf_iterator<char>{std::cin}, {});
        auto failed =
            s::SecretFileTransaction::set(std::move(tx), {std::move(service), std::move(account)},
                                          std::move(input), access, 12345678);
        if (failed)
            return error(*failed);
    } else if (mode == "get") {
        auto value = tx.get({std::move(service), std::move(account)}, access);
        if (auto* failure = std::get_if<s::StoreFailure>(&value))
            return error(*failure);
        std::cout << "ok\n" << std::get<std::string>(value);
        return 0;
    } else
        return 4;
    std::cout << "ok\n";
    return 0;
}
