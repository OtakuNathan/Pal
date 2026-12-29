#include "pal_native/model_registry.hpp"
#include <dlfcn.h>
#include <cstdlib>
#include <iostream>
#include <functional>
#include <source_location>
#include "fixture_worker.hpp"
#include "pal_native/interop/posix/loader/credit.hpp"
namespace transfer = pal::native_v1::transfer;
#if defined(__cpp_exceptions) || defined(__EXCEPTIONS)
#error "model registry driver must compile without exceptions"
#endif
namespace m = pal::native_v1::model;
#define check(...) check_at((__VA_ARGS__), std::source_location::current())
void check_at(bool ok, std::source_location loc) {
    if (!ok) {
        std::cerr << "native model registry invariant failed at " << loc.line() << "\n";
        std::abort();
    }
}
template <class R> R run(m::BoundInvocation<R> operation) {
    std::optional<R> result;
    transfer::move(operation).start([out = &result](portal::async_result<R> receipt) noexcept {
        check(receipt.has_value());
        out->emplace(*transfer::move(receipt).value);
    });
    check(result.has_value());
    return *transfer::move(result);
}
template <class R> void refused(m::BoundInvocation<R> operation, std::errc expected) {
    bool done = false;
    transfer::move(operation).start(
        [out = &done, expected](portal::async_result<R> receipt) noexcept {
            check(!receipt.has_value() && receipt.error.code == expected);
            *out = true;
        });
    check(done);
}
// The matching portal::ff adapter may reenter the owner and destroy the
// submitted operation before the submission stack has unwound.
void invocation_receipts() {
    using Call = pal::native_v1::lane::Invocation<int>;
    using Reply = portal::async_result<int>;
    using Owner = pal::native_v1::LanePin<int>;
    auto owner = Owner::make(42);
    int completions = 0;
    auto inline_call = Call::bind(owner, [](Owner pin, auto done) noexcept {
        done.finish(Reply(*pin.get()));
        done.finish(Reply(-1));
        return portal::async_submission::accept();
    });
    transfer::move(inline_call).start([count = &completions, source = &owner](Reply r) noexcept {
        check(r.has_value() && *r.value == 42);
        ++*count;
        auto refused = Call::bind(*source, [](Owner, auto) noexcept {
            return portal::async_submission::reject(
                std::make_error_code(std::errc::device_or_resource_busy));
        });
        transfer::move(refused).start([count](Reply nested) noexcept {
            check(!nested.has_value() && nested.error.code == std::errc::device_or_resource_busy);
            ++*count;
        });
    });
    check(completions == 2 && owner.use_count() == 1);
    std::optional<std::function<void()>> resume;
    auto deferred = Call::bind(owner, [slot = &resume](Owner, auto done) noexcept {
        slot->emplace([done]() noexcept { done.finish(Reply(7)); });
        return portal::async_submission::accept();
    });
    transfer::move(deferred).start([slot = &resume, count = &completions](Reply r) noexcept {
        check(r.has_value() && *r.value == 7);
        slot->reset();
        ++*count;
    });
    check(completions == 2 && owner.use_count() == 2);
    auto stale = resume;
    (*resume)();
    check(!resume && completions == 3 && owner.use_count() == 1);
    (*stale)();
    check(completions == 3);
}
int main(int argc, char** argv) {
    invocation_receipts();
    check(argc == 4 || argc == 5);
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
    if (argc == 5)
        check(registry.publish(argv[4], config, {}).code == m::RegistryCode::abi_mismatch);
    check(registry.bind("test").status().code == m::RegistryCode::missing);
    check(registry.publish("relative.so", config, {}).code == m::RegistryCode::invalid_path);
    auto wrong = config;
    wrong.shape.value.assign("wrong");
    check(registry.publish(file, wrong, {}).code == m::RegistryCode::abi_mismatch);
    wrong.shape.value.assign(config.shape.value);
    wrong.model_id.assign("bad");
    check(registry.publish(file, wrong, {}).code == m::RegistryCode::bind_refused);
    check(registry.publish_composed({}, file, strategy, config, {}).code ==
          m::RegistryCode::invalid_path);
    check(registry.publish_composed(file, file, strategy, config, {}).code ==
          m::RegistryCode::entry_missing);
    check(registry.publish_composed(assembly, file, strategy, wrong, {}).code ==
          m::RegistryCode::bind_refused);
    check(bool(registry.publish_composed(assembly, file, strategy, config, {})));
    {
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
            for (auto it = services.value.begin(); it != services.value.end(); ++it)
                check(std::holds_alternative<m::CacheTurnRetired>(
                    run(it->retire_cache_turn({"turn"}))));
        }
        refused(transfer::move(stale), std::errc::operation_canceled);
        check(std::holds_alternative<m::Activity>(run(old.next({stream}))));
        check(std::holds_alternative<m::Joined>(run(old.close({stream}))));
    }
    check(registry.collect_retired().value == 1);
    {
        auto current = registry.bind("test");
        check(std::get<m::Counted>(run(current.count({{}, 100}))).input_tokens == 42);
        fixture::Worker foreign([owner = &registry, bound = &current]() noexcept {
            check(owner->bind("test").status().code == m::RegistryCode::wrong_owner);
            check(owner->settlement_services().status.code == m::RegistryCode::wrong_owner);
            refused(bound->count({{}, 100}), std::errc::operation_not_permitted);
        });
        foreign.join();
        auto draining = registry.shutdown();
        check(bool(draining.status) && !draining.joined);
        check(registry.bind("test").status().code == m::RegistryCode::closed);
        check(registry.settlement_services().status.code == m::RegistryCode::closed);
    }
    check(bool(registry.shutdown()));
#ifdef RTLD_NOLOAD
    for (auto path : {file.c_str(), assembly.c_str(), strategy.c_str()}) {
        pal::native_v1::interop::Library pin(path, RTLD_NOW | RTLD_NOLOAD);
        check(!pin);
    }
#endif
    std::cout
        << "native model registry typed failures, Lease authority, actual no-exception image retirement verified\n";
}
