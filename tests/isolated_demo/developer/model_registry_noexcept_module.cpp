#include "pal_native/model_service.hpp"
#if defined(__cpp_exceptions) || defined(__EXCEPTIONS)
#error "model registry test image must compile without exceptions"
#endif
namespace m = pal::native_v1::model;
namespace {
struct Context {
    bool open = false;
};
template <class R, class F> portal::invocation<R> call(std::shared_ptr<Context> owner, F fn) {
    return portal::erase_invocation(portal::make_invocation<R>(
        std::move(owner), [fn = std::move(fn)](Context& context, auto token) mutable noexcept {
            token.finish(portal::async_result<R>(fn(context)));
            return portal::async_submission::accept();
        }));
}
m::Failure invalid() {
    return {
        m::FailureKind::invalid_request, m::Extent::not_submitted, "stub invalid", {}, nullptr, {}};
}
class Stub final : public m::Service {
    std::shared_ptr<Context> context_ = std::make_shared<Context>();
    // Keep the common policy across old/new generation overlap, rather
    // than dropping its access on the assembly call stack.
    std::optional<m::StrategyAccess> strategy_;

  public:
    explicit Stub(std::optional<m::StrategyAccess> strategy) : strategy_(std::move(strategy)) {}
    portal::invocation<m::GenerateResult> generate(m::Generate) override {
        return call<m::GenerateResult>(context_, [](Context& c) -> m::GenerateResult {
            if (c.open)
                return invalid();
            c.open = true;
            return m::StreamOpened{{1}};
        });
    }
    portal::invocation<m::AuxPrepareResult> prepare_aux(m::PrepareAux) override {
        return call<m::AuxPrepareResult>(context_,
                                         [](Context&) -> m::AuxPrepareResult { return invalid(); });
    }
    portal::invocation<m::RecoveryResult> recover_transform(m::RecoveryTransform) override {
        return call<m::RecoveryResult>(context_,
                                       [](Context&) -> m::RecoveryResult { return invalid(); });
    }
    portal::invocation<m::Observation> next(m::Next arg) override {
        return call<m::Observation>(context_, [arg](Context& c) -> m::Observation {
            if (!c.open || arg.id.value != 1)
                return invalid();
            return m::Activity{};
        });
    }
    portal::invocation<m::CancelResult> cancel(m::Cancel arg) override {
        return call<m::CancelResult>(context_, [arg](Context& c) -> m::CancelResult {
            if (!c.open || arg.id.value != 1)
                return invalid();
            return m::CancelSignalled{};
        });
    }
    portal::invocation<m::CloseResult> close(m::Close arg) override {
        return call<m::CloseResult>(context_, [arg](Context& c) -> m::CloseResult {
            if (!c.open || arg.id.value != 1)
                return invalid();
            c.open = false;
            return m::Joined{};
        });
    }
    portal::invocation<m::CloseResult> deactivate_transport(m::DeactivateTransport) override {
        return call<m::CloseResult>(context_,
                                    [](Context&) -> m::CloseResult { return m::Joined{}; });
    }
    portal::invocation<m::CacheRetireResult> retire_cache_turn(m::RetireCacheTurn) override {
        return call<m::CacheRetireResult>(
            context_, [](Context&) -> m::CacheRetireResult { return m::CacheTurnRetired{}; });
    }
    portal::invocation<m::GenerateResult> prepare_keepalive(m::PrepareKeepalive) override {
        return call<m::GenerateResult>(context_,
                                       [](Context&) -> m::GenerateResult { return invalid(); });
    }
    portal::invocation<m::CloseResult> drop_keepalive(m::DropKeepalive) override {
        return call<m::CloseResult>(context_,
                                    [](Context&) -> m::CloseResult { return m::Joined{}; });
    }
    portal::invocation<m::CompactResult> compact(m::Compact) override {
        return call<m::CompactResult>(context_,
                                      [](Context&) -> m::CompactResult { return invalid(); });
    }
    portal::invocation<m::CountResult> count(m::Count) override {
        return call<m::CountResult>(context_,
                                    [](Context&) -> m::CountResult { return m::Counted{42}; });
    }
    bool quiescent() const noexcept override {
        return !context_->open;
    }
};
m::Service* create(m::EndpointConfig const& config, m::IoPorts) noexcept {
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
