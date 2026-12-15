#include "archive_redaction.hpp"
#include <iostream>
#include <string_view>
#include <nlohmann/json.hpp>

#if !defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) || defined(__cpp_exceptions)
#error "archive redaction driver must disable exceptions"
#endif

int main(int argc, char** argv) {
    using namespace pal::native_v1::security;
    if (argc == 2 && std::string_view(argv[1]) == "--self-test") {
        auto service = redact_service_log("Authorization: Bearer fixture-token ?api_key=fixture");
        auto invalid = redact_service_log(std::string(1, char(0xff)));
        if (service != ArchiveRedaction{std::string(
                           "Authorization: Bearer <redacted> ?api_key=<redacted>")} ||
            invalid != ArchiveRedaction{ArchiveRedactionFailure::invalid_text})
            return 1;
        auto ordinary = redact_archive_text("ordinary 中文");
        auto header = redact_archive_text("Authorization: Bearer fixture");
        auto escaped = redact_archive_text(R"rx("example\npassword=fixture\nnext")rx");
        auto refused = redact_archive_text(R"rx("\ud800 password=fixture")rx");
        if (ordinary != ArchiveRedaction{std::string("ordinary 中文")} ||
            header != ArchiveRedaction{std::string("Authorization: [redacted]")} ||
            escaped !=
                ArchiveRedaction{std::string(R"rx("example\npassword=[redacted]\nnext")rx")} ||
            refused != ArchiveRedaction{ArchiveRedactionFailure::invalid_text})
            return 1;
        return 0;
    }
    if (argc != 1)
        return 2;
    std::string line;
    while (std::getline(std::cin, line)) {
        auto input = nlohmann::json::parse(line, nullptr, false);
        if (!input.is_string()) {
            std::cout << "{\"error\":\"input\"}\n";
            continue;
        }
        auto value = redact_archive_text(input.get<std::string>());
        if (auto* failure = std::get_if<ArchiveRedactionFailure>(&value))
            std::cout << nlohmann::json{{"error", static_cast<int>(*failure)}}.dump() << '\n';
        else
            std::cout << nlohmann::json{{"text", std::move(std::get<std::string>(value))}}.dump()
                      << '\n';
    }
}
