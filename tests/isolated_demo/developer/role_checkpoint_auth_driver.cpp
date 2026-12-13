#include "role_checkpoint_auth.hpp"
#include "role_checkpoint_file.hpp"
#include "role_checkpoint_replay.hpp"
#include <cassert>
#include <iostream>

int main(int argc, char** argv) {
    namespace auth = pal::native_v1::history::role_checkpoint_auth;
    using Json = pal::native_v1::ir::Json;
    if (argc == 1) {
        auto refused = auth::authenticate("", "{}");
        assert(refused.code == auth::Code::invalid_envelope && refused.plaintext.empty());
        namespace replay = pal::native_v1::history::role_checkpoint_replay;
        auto projected = replay::project_l1(
            R"json({"private_unrelated":"not released","runtime_snapshot":{"modules":{"memory":{"payload":{"l1_turns":[{"messages":[{"wide":123456789012345678901234567890}]}]}}}}})json");
        assert(projected.code == replay::Code::ok &&
               projected.turns ==
                   R"json([{"messages":[{"wide":123456789012345678901234567890}]}])json");
        assert(
            replay::project_l1(
                R"json({"runtime_snapshot":{"modules":{"memory":{"payload":{"l1_turns":{}}}}}})json")
                .code == replay::Code::history);
        assert(replay::observe("", ".", "attempt", std::string(64, '0'), "workflow", "stage", 1)
                   .code == replay::Code::invalid_binding);
        return 0;
    }
    if (argc == 9 && std::string_view(argv[1]) == "replay") {
        namespace replay = pal::native_v1::history::role_checkpoint_replay;
        std::uint64_t fence{};
        auto raw = std::string_view(argv[8]);
        auto parsed = std::from_chars(raw.data(), raw.data() + raw.size(), fence);
        if (parsed.ec != std::errc{} || parsed.ptr != raw.data() + raw.size())
            return 2;
        auto result = replay::observe(argv[2], argv[3], argv[4], argv[5], argv[6], argv[7], fence);
        std::cout << Json{{"code", static_cast<unsigned>(result.code)},
                          {"file_code", static_cast<unsigned>(result.file_code)},
                          {"stage", static_cast<unsigned>(result.stage)},
                          {"system", result.system},
                          {"auth_code", static_cast<unsigned>(result.auth_code)},
                          {"turns", std::move(result.turns)}}
                         .dump()
                  << '\n';
        return 0;
    }
    if (argc == 3 && std::string_view(argv[1]) == "seal") {
        std::string record;
        if (!std::getline(std::cin, record))
            return 2;
        auto result = auth::seal(argv[2], std::move(record));
        std::cout << Json{{"code", static_cast<unsigned>(result.code)},
                          {"system", result.system},
                          {"envelope", std::move(result.envelope)},
                          {"field", std::move(result.field)}}
                         .dump()
                  << '\n';
        return 0;
    }
    if (argc == 3 && std::string_view(argv[1]) == "inventory") {
        namespace file = pal::native_v1::history::role_checkpoint_file;
        auto observed = file::inventory(argv[2]);
        auto status = observed.status;
        std::cout << Json{{"code", static_cast<unsigned>(status.code)},
                          {"stage", static_cast<unsigned>(status.stage)},
                          {"system", status.system},
                          {"extent", static_cast<unsigned>(status.extent)},
                          {"cleanup", status.cleanup},
                          {"sessions", std::move(observed.sessions)}}
                         .dump()
                  << '\n';
        return 0;
    }
    if (argc == 4) {
        namespace file = pal::native_v1::history::role_checkpoint_file;
        file::Receipt result;
        if (std::string_view(argv[1]) == "read")
            result = file::read(argv[2], argv[3]);
        else if (std::string_view(argv[1]) == "retire")
            result = file::retire(argv[2], argv[3]);
        else if (std::string_view(argv[1]) == "publish") {
            std::string record;
            if (!std::getline(std::cin, record))
                return 2;
            result = file::publish(argv[2], argv[3], std::move(record));
        } else
            return 2;
        std::cout << Json{{"code", static_cast<unsigned>(result.code)},
                          {"stage", static_cast<unsigned>(result.stage)},
                          {"system", result.system},
                          {"extent", static_cast<unsigned>(result.extent)},
                          {"cleanup", result.cleanup},
                          {"raw", std::move(result.raw)}}
                         .dump()
                  << '\n';
        return 0;
    }
    if (argc != 2)
        return 2;
    std::string envelope;
    if (!std::getline(std::cin, envelope))
        return 2;
    auto result = auth::authenticate(argv[1], std::move(envelope));
    std::cout << Json{{"code", static_cast<unsigned>(result.code)},
                      {"plaintext", std::move(result.plaintext)},
                      {"field", std::move(result.field)}}
                     .dump()
              << '\n';
    return 0;
}
