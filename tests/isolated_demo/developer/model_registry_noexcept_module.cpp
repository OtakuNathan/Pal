#include "pal_native/model_service.hpp"
#if defined(__cpp_exceptions) || defined(__EXCEPTIONS)
#error "model registry test image must compile without exceptions"
#endif
namespace m = pal::native_v1::model;
namespace {
struct Context {
    bool open = false;
};
template <class R, class F>
pal::native_v1::lane::Invocation<R> call(flux_foundry::lite_ptr<Context> owner, F fn) {
    return pal::native_v1::lane::Invocation<R>::bind(
        std::move(owner), [fn = std::move(fn)](auto context, auto token) mutable noexcept {
            token.finish(portal::async_result<R>(fn(*context)));
            return portal::async_submission::accept();
        });
}
m::Failure invalid() {
    return {
        m::FailureKind::invalid_request, m::Extent::not_submitted, "stub invalid", {}, nullptr, {}};
}
class Stub final : public m::Service {
    flux_foundry::lite_ptr<Context> context_ = flux_foundry::make_lite_ptr<Context>();
    // Keep the common policy across old/new generation overlap, rather
    // than dropping its access on the assembly call stack.
    std::optional<m::StrategyAccess> strategy_;

  public:
    explicit Stub(std::optional<m::StrategyAccess> strategy) : strategy_(std::move(strategy)) {}
    pal::native_v1::lane::Invocation<m::GenerateResult> generate(m::Generate) override {
        return call<m::GenerateResult>(context_, [](Context& c) -> m::GenerateResult {
            if (c.open)
                return invalid();
            c.open = true;
            return m::StreamOpened{{1}};
        });
    }
    pal::native_v1::lane::Invocation<m::AuxPrepareResult> prepare_aux(m::PrepareAux) override {
        return call<m::AuxPrepareResult>(context_,
                                         [](Context&) -> m::AuxPrepareResult { return invalid(); });
    }
    pal::native_v1::lane::Invocation<m::RecoveryResult>
    recover_transform(m::RecoveryTransform) override {
        return call<m::RecoveryResult>(context_,
                                       [](Context&) -> m::RecoveryResult { return invalid(); });
    }
    pal::native_v1::lane::Invocation<m::Observation> next(m::Next arg) override {
        return call<m::Observation>(context_, [arg](Context& c) -> m::Observation {
            if (!c.open || arg.id.value != 1)
                return invalid();
            return m::Activity{};
        });
    }
    pal::native_v1::lane::Invocation<m::CancelResult> cancel(m::Cancel arg) override {
        return call<m::CancelResult>(context_, [arg](Context& c) -> m::CancelResult {
            if (!c.open || arg.id.value != 1)
                return invalid();
            return m::CancelSignalled{};
        });
    }
    pal::native_v1::lane::Invocation<m::CloseResult> close(m::Close arg) override {
        return call<m::CloseResult>(context_, [arg](Context& c) -> m::CloseResult {
            if (!c.open || arg.id.value != 1)
                return invalid();
            c.open = false;
            return m::Joined{};
        });
    }
    pal::native_v1::lane::Invocation<m::CloseResult>
    deactivate_transport(m::DeactivateTransport) override {
        return call<m::CloseResult>(context_,
                                    [](Context&) -> m::CloseResult { return m::Joined{}; });
    }
    pal::native_v1::lane::Invocation<m::CacheRetireResult>
    retire_cache_turn(m::RetireCacheTurn) override {
        return call<m::CacheRetireResult>(
            context_, [](Context&) -> m::CacheRetireResult { return m::CacheTurnRetired{}; });
    }
    pal::native_v1::lane::Invocation<m::GenerateResult>
    prepare_keepalive(m::PrepareKeepalive) override {
        return call<m::GenerateResult>(context_,
                                       [](Context&) -> m::GenerateResult { return invalid(); });
    }
    pal::native_v1::lane::Invocation<m::CloseResult> drop_keepalive(m::DropKeepalive) override {
        return call<m::CloseResult>(context_,
                                    [](Context&) -> m::CloseResult { return m::Joined{}; });
    }
    pal::native_v1::lane::Invocation<m::CompactResult> compact(m::Compact) override {
        return call<m::CompactResult>(context_,
                                      [](Context&) -> m::CompactResult { return invalid(); });
    }
    pal::native_v1::lane::Invocation<m::CountResult> count(m::Count) override {
        return call<m::CountResult>(context_,
                                    [](Context&) -> m::CountResult { return m::Counted{42}; });
    }
    bool quiescent() const noexcept override {
        return !context_->open;
    }
};
m::Service* create(m::EndpointConfig config, m::IoPorts) noexcept {
    if (config.model_id != "valid")
        return nullptr;
    return new Stub(config.strategy);
}
void destroy(m::Service* service) noexcept {
    delete service;
}
}
extern "C" __attribute__((visibility("default"))) m::ModuleV1 const*
pal_model_module_v1() noexcept {
    static const m::ModuleV1 descriptor{m::module_abi, sizeof(m::ModuleV1), "test_noexcept", create,
                                        destroy};
    return &descriptor;
}
