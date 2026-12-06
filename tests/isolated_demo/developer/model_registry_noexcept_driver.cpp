#include "pal_native/model_registry.hpp"
#include <dlfcn.h>
#include <cstdlib>
#include <iostream>
#include <source_location>
#include <thread>
#if defined(__cpp_exceptions) || defined(__EXCEPTIONS)
#error "model registry driver must compile without exceptions"
#endif
namespace m = pal::native_v1::model;
void check(bool ok, std::source_location loc = std::source_location::current()) {
    if (!ok) {
        std::cerr << "native model registry invariant failed at " << loc.line() << "\n";
        std::abort();
    }
}
template <class R> R run(m::BoundInvocation<R> operation) {
    std::optional<R> result;
    std::move(operation).start([&](portal::async_result<R> receipt) noexcept {
        check(receipt.has_value());
        result.emplace(std::move(*receipt.value));
    });
    check(result.has_value());
    return std::move(*result);
}
template <class R> void refused(m::BoundInvocation<R> operation, std::errc expected) {
    bool done = false;
    std::move(operation).start([&](portal::async_result<R> receipt) noexcept {
        check(!receipt.has_value() && receipt.error.code == expected);
        done = true;
    });
    check(done);
}
int main(int argc, char** argv) {
    check(argc == 4);
    auto file = std::filesystem::path(argv[1]);
    auto assembly = std::filesystem::path(argv[2]);
    auto strategy = std::filesystem::path(argv[3]);
    m::EndpointConfig config{"test",
                             "valid",
                             "http://localhost",
                             {"test_noexcept"},
                             {},
                             pal::native_v1::ir::Json::object()};
    m::Registry registry;
    check(registry.bind("test").status().code == m::RegistryCode::missing);
    check(registry.publish("relative.so", config, {}).code == m::RegistryCode::invalid_path);
    auto wrong = config;
    wrong.shape.value = "wrong";
    check(registry.publish(file, wrong, {}).code == m::RegistryCode::abi_mismatch);
    wrong.shape.value = config.shape.value;
    wrong.model_id = "bad";
    check(registry.publish(file, wrong, {}).code == m::RegistryCode::bind_refused);
    check(registry.publish_composed({}, file, strategy, config, {}).code ==
          m::RegistryCode::invalid_path);
    check(registry.publish_composed(file, file, strategy, config, {}).code ==
          m::RegistryCode::entry_missing);
    check(registry.publish_composed(assembly, file, strategy, wrong, {}).code ==
          m::RegistryCode::bind_refused);
    check(bool(registry.publish_composed(assembly, file, strategy, config, {})));
    auto old = registry.bind("test");
    check(bool(old));
    // An invalid model image cannot trigger direct shape creation or retire
    // the current generation.
    check(registry.publish_composed(file, file, strategy, config, {}).code ==
          m::RegistryCode::entry_missing);
    check(registry.publish_composed(assembly, file, file, config, {}).code ==
          m::RegistryCode::entry_missing);
    check(registry.publish_composed(assembly, file, {}, config, {}).code ==
          m::RegistryCode::invalid_path);
    check(registry.bind("test").same_generation(old));
    auto stale = old.generate({{}, "late", true, 100});
    auto opened = run(old.generate({{}, "first", true, 100}));
    check(std::holds_alternative<m::StreamOpened>(opened));
    auto stream = std::get<m::StreamOpened>(opened).id;
    check(bool(registry.publish_composed(assembly, file, strategy, config, {})));
    check(registry.retired_count().value == 1 && registry.collect_retired().value == 0);
    {
        auto services = registry.settlement_services();
        check(bool(services) && services.value.size() == 2);
        for (auto const& service : services.value)
            check(std::holds_alternative<m::CacheTurnRetired>(
                run(service.retire_cache_turn({"turn"}))));
    }
    refused(std::move(stale), std::errc::operation_canceled);
    check(std::holds_alternative<m::Activity>(run(old.next({stream}))));
    check(std::holds_alternative<m::Joined>(run(old.close({stream}))));
    old = {};
    check(registry.collect_retired().value == 1);
    auto current = registry.bind("test");
    check(std::get<m::Counted>(run(current.count({{}, 100}))).input_tokens == 42);
    std::thread foreign([&] {
        check(registry.bind("test").status().code == m::RegistryCode::wrong_owner);
        check(registry.settlement_services().status.code == m::RegistryCode::wrong_owner);
        refused(current.count({{}, 100}), std::errc::operation_not_permitted);
    });
    foreign.join();
    auto draining = registry.shutdown();
    check(bool(draining.status) && !draining.joined);
    check(registry.bind("test").status().code == m::RegistryCode::closed);
    check(registry.settlement_services().status.code == m::RegistryCode::closed);
    current = {};
    check(bool(registry.shutdown()));
#ifdef RTLD_NOLOAD
    auto library = ::dlopen(file.c_str(), RTLD_NOW | RTLD_NOLOAD);
    if (library)
        ::dlclose(library);
    check(library == nullptr);
    auto model_library = ::dlopen(assembly.c_str(), RTLD_NOW | RTLD_NOLOAD);
    if (model_library)
        ::dlclose(model_library);
    check(model_library == nullptr);
    auto strategy_library = ::dlopen(strategy.c_str(), RTLD_NOW | RTLD_NOLOAD);
    if (strategy_library)
        ::dlclose(strategy_library);
    check(strategy_library == nullptr);
#endif
    std::cout
        << "native model registry typed failures, Lease authority, actual no-exception image retirement verified\n";
}
