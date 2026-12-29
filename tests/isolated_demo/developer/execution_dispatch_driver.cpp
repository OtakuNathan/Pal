#include "dispatch_index.hpp"
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <thread>
#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) &&                                                   \
    (defined(__cpp_exceptions) || defined(__EXCEPTIONS))
#error "Native routing driver must compile with exceptions disabled"
#endif
using namespace pal::native_v1::execution;
void check(bool value) {
    if (!value) {
        std::cerr << "execution route contract failed\n";
        std::abort();
    }
}
Manifest valid() {
    return {42,
            {{"direct", "op_direct", Mode::direct, true, 1},
             {"hidden", "op_target", Mode::indirect, false, 2},
             {"exposed", "op_target", Mode::indirect, true, 3}},
            {{"op_direct", "__singleton__", 1}, {"op_target", "z", 2}, {"op_target", "a", 3}}};
}
void tests() {
    auto result = DispatchIndex::compile(valid());
    check(std::holds_alternative<DispatchIndex>(result));
    auto const& routes = std::get<DispatchIndex>(result);
    check(routes.generation() == 42);
    check(routes.resolve("direct", Mode::direct).token == 1);
    auto wrong = routes.resolve("hidden", Mode::direct);
    check(wrong.outcome.code == Code::wrong_mode && wrong.token == 2 &&
          wrong.mode == Mode::indirect);
    check(routes.resolve("missing", Mode::any).outcome.code == Code::unknown_alias);
    check(routes.resolve("direct", static_cast<Mode>(42)).outcome.code == Code::invalid_mode);
    check(routes.model_mode("hidden") == Mode::direct &&
          routes.model_mode("exposed") == Mode::indirect);
    check(routes.model_mode(" exposed ") == Mode::direct);
    auto model = routes.select_model("exposed", "exposed");
    check(model.route.outcome.code == Code::ok && model.intent == Mode::indirect &&
          model.route.token == 3);
    auto padded = routes.select_model(" exposed ", "exposed");
    check(padded.route.outcome.code == Code::wrong_mode && padded.intent == Mode::direct &&
          padded.route.token == 3);
    auto hidden = routes.select_model("hidden", "hidden");
    check(hidden.route.outcome.code == Code::wrong_mode && hidden.intent == Mode::direct &&
          hidden.route.token == 2);
    check(routes.canonical("hidden").canonical == "op_target");
    check(routes.canonical("op_target").outcome.code == Code::unknown_alias);
    check(routes.binding("op_target", "a").token == 3);
    check(routes.binding("op_target", "__singleton__").outcome.code == Code::unknown_binding);
    check(routes.targets("op_target").targets == std::vector<std::string>({"a", "z"}));
    check(routes.targets("op_direct").targets.empty());
    auto newer = valid();
    newer.generation = 43;
    newer.aliases.erase(newer.aliases.begin() + 2);
    auto replacement = DispatchIndex::compile(std::move(newer));
    check(std::get<DispatchIndex>(replacement).resolve("exposed", Mode::any).outcome.code ==
          Code::unknown_alias);
    check(routes.resolve("exposed", Mode::any).token == 3);
    auto invalid = valid();
    invalid.aliases[0].provider_visible = false;
    check(std::get<Outcome>(DispatchIndex::compile(std::move(invalid))).code ==
          Code::invalid_manifest);
    auto dup = valid();
    dup.aliases[1].alias = "direct";
    check(std::get<Outcome>(DispatchIndex::compile(std::move(dup))).code == Code::duplicate);
    auto dup_slot = valid();
    dup_slot.bindings[1].token = 1;
    check(std::get<Outcome>(DispatchIndex::compile(std::move(dup_slot))).code == Code::duplicate);
    auto dup_target = valid();
    dup_target.bindings[2].target = "z";
    check(std::get<Outcome>(DispatchIndex::compile(std::move(dup_target))).code == Code::duplicate);
    auto bad = valid();
    bad.aliases[0].canonical = "missing";
    check(std::get<Outcome>(DispatchIndex::compile(std::move(bad))).code == Code::invalid_manifest);
    // Immutable read-only access is safe from concurrent consumers without
    // a shared mutable route or any handler admission side effect.
    std::vector<std::thread> readers;
    for (int i = 0; i < 4; ++i)
        readers.emplace_back([&] {
            for (int n = 0; n < 10000; ++n)
                check(routes.resolve("hidden", Mode::indirect).token == 2 &&
                      routes.binding("op_target", "a").token == 3);
        });
    for (auto& reader : readers)
        reader.join();
    std::cout << "native immutable execution routing passed\n";
}
void benchmark() {
    for (int count : {100, 10000}) {
        Manifest manifest{1, {}, {}};
        std::vector<std::string> names;
        for (int i = 0; i < count; ++i) {
            auto suffix = std::to_string(i);
            names.push_back("tool" + suffix);
            auto canonical = "op_" + suffix;
            manifest.aliases.push_back(
                {names.back(), canonical, Mode::direct, true, static_cast<std::uint64_t>(i + 1)});
            manifest.bindings.push_back(
                {canonical, "__singleton__", static_cast<std::uint64_t>(i + 1)});
        }
        auto compiled = DispatchIndex::compile(std::move(manifest));
        auto const& routes = std::get<DispatchIndex>(compiled);
        constexpr int samples = 1000000;
        for (bool model : {false, true}) {
            std::uint64_t checksum = 0;
            auto start = std::chrono::steady_clock::now();
            for (int i = 0; i < samples; ++i) {
                auto const& name = names[(static_cast<std::uint64_t>(i) * 9973) % count];
                checksum += model ? routes.select_model(name, name).route.token
                                  : routes.resolve(name, Mode::direct).token;
            }
            auto elapsed =
                std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start)
                    .count();
            std::cout << "aliases=" << count << " mode=" << (model ? "model" : "direct")
                      << " queries=" << samples << " mean_ns=" << elapsed / samples
                      << " checksum=" << checksum << "\n";
        }
    }
}
int main(int argc, char** argv) {
    if (argc > 1 && std::string_view(argv[1]) == "--benchmark")
        benchmark();
    else
        tests();
}
