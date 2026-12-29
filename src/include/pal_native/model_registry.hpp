#pragma once
#include "pal_native/model_cache_lifetime.hpp"
#include "pal_native/model_binding_policy.hpp"
#include "pal_native/model_assembly.hpp"
#include "pal_native/model_registry_status.hpp"
#include <filesystem>
#include <system_error>

namespace pal::native_v1::model {
class Generation;
class ModelHostState;
namespace retry {
class Attempt;
}
namespace detail {
std::error_code admission_error(Generation const*, bool new_work) noexcept;
void enter(Generation*) noexcept;
void leave(Generation*) noexcept;
struct CallGuard {
    Generation* generation;
    explicit CallGuard(Generation* g) noexcept : generation(g) {
        enter(g);
    }
    ~CallGuard() {
        leave(generation);
    }
};
}
// One Portal lane invocation plus a native lifetime/admission guard. FF's
// concrete invocation adapter consumes this directly: do not allocate a
// second Portal operation state merely to keep the .so pinned.
template <class R> class BoundInvocation final {
    LanePin<Generation> generation_;
    using Call = lane::Invocation<R>;
    std::variant<std::error_code, Call> prepared_;
    bool new_work_;
    template <class Handler> struct Callback {
        LanePin<Generation> pin;
        Handler handler;
        void operator()(portal::async_result<R> result) noexcept {
            detail::CallGuard callback_guard(pin.get());
            handler(transfer::move(result));
        }
    };

  public:
    using result_type = R;
    BoundInvocation(LanePin<Generation> generation, std::error_code error, bool start) noexcept
        : generation_(transfer::move(generation)), prepared_(error), new_work_(start) {}
    BoundInvocation(LanePin<Generation> generation, Call call, bool start) noexcept
        : generation_(transfer::move(generation)), prepared_(transfer::move(call)),
          new_work_(start) {}
    BoundInvocation(BoundInvocation&&) noexcept = default;
    BoundInvocation(BoundInvocation const&) = delete;
    // Member order matters: destroy module-owned invocation before the pin.
    template <class Handler> void start(Handler handler) && {
        if (auto* refusal = std::get_if<std::error_code>(&prepared_)) {
            handler(portal::async_result<R>(portal::async_error_tag, *refusal));
            return;
        }
        auto pin = std::exchange(generation_, {});
        auto error = pin ? detail::admission_error(pin.get(), new_work_)
                         : std::make_error_code(std::errc::operation_canceled);
        if (error) {
            prepared_.template emplace<std::error_code>(error);
            handler(portal::async_result<R>(portal::async_error_tag, error));
            return;
        }
        detail::CallGuard guard(pin.get());
        auto call = std::get<Call>(
            std::exchange(prepared_, std::make_error_code(std::errc::operation_canceled)));
        transfer::move(call).start(Callback<Handler>{pin, transfer::move(handler)});
    }
};
class BoundService {
    friend class Registry;
    friend class retry::Attempt;
    friend class ModelHostState;
    // Only the owner-pinned logical attempt can mint a continuation. Public
    // generate remains new-work admission and refuses retired generations.
    bool admits_new() const noexcept;
    // Owner-only data descriptor; a physical carrier and Book remain distinct.
    RegistryValue<CacheLifetime> describe_cache_descriptor(CacheLifetimeQuery value) const noexcept;
    RegistryValue<CacheLifetime> describe_cache(CacheLifetimeQuery value) const noexcept;
    BoundInvocation<GenerateResult> continue_generation(Generate value) const;
    BoundInvocation<RecoveryResult> continue_recovery_transform(RecoveryTransform value) const;
    BoundInvocation<AuxPrepareResult> continue_recovery_count(PrepareAux value) const;
    explicit BoundService(RegistryStatus status) : status_(status) {}
    explicit BoundService(LanePin<Generation> generation)
        : generation_(transfer::move(generation)), status_{} {}

  public:
    BoundService() = default;
    explicit operator bool() const noexcept {
        return bool(generation_);
    }
    [[nodiscard]] bool same_generation(BoundService other) const noexcept {
        return generation_ && generation_ == other.generation_;
    }
    [[nodiscard]] RegistryStatus status() const noexcept {
        return !generation_ && status_.code == RegistryCode::ok
                   ? RegistryStatus{RegistryCode::missing}
                   : status_;
    }
#define PAL_MODEL_RPC(Name, Result, Argument, Mode) BoundInvocation<Result> Name(Argument) const;
#include "pal_native/model_service.def"
#undef PAL_MODEL_RPC
  private:
    LanePin<Generation> generation_;
    RegistryStatus status_{RegistryCode::missing};
};
// Single-owner publication. Old generations remain strongly anchored until
// every service handle, outstanding invocation and stream has joined. Call
// collect_retired only from the owning loop at a quiescent command boundary.
class Registry final {
  public:
    Registry();
    ~Registry();
    Registry(Registry const&) = delete;
    Registry& operator=(Registry const&) = delete;
    [[nodiscard]] RegistryStatus publish(std::filesystem::path, EndpointConfig, IoPorts) noexcept;
    [[nodiscard]] RegistryStatus publish_composed(std::filesystem::path assembly,
                                                  std::filesystem::path shape,
                                                  std::filesystem::path strategy, EndpointConfig,
                                                  IoPorts) noexcept;
    [[nodiscard]] BoundService bind(std::string) const noexcept;
    [[nodiscard]] RegistryValue<CacheLifetime> describe_cache(std::filesystem::path,
                                                              CacheLifetimeQuery) const noexcept;
    [[nodiscard]] RegistryValue<BindingStrategyPlan>
    resolve_shape_strategy(std::filesystem::path shape, std::string shape_id,
                           std::filesystem::path strategy, std::string strategy_id,
                           BindingPolicyQuery) const noexcept;
    [[nodiscard]] RegistryValue<BindingPolicy>
    describe_binding(std::filesystem::path image, BindingPolicyQuery query) const noexcept {
        return describe_binding(transfer::move(image), transfer::move(query), {});
    }
    [[nodiscard]] RegistryValue<BindingPolicy>
    describe_binding(std::filesystem::path, BindingPolicyQuery,
                     std::string expected_identity) const noexcept;
    using AccessSelection =
        std::variant<AccessSelectionResult, BoundInvocation<AccessSelectionResult>>;
    [[nodiscard]] AccessSelection on_user_selected(std::filesystem::path, ColdAccessSelection,
                                                   IoPorts) noexcept;
    // Detached settlement pins include replaced images still owning streams.
    [[nodiscard]] RegistryValue<std::vector<BoundService>> settlement_services() const noexcept;
    [[nodiscard]] RegistryStatus retire(std::string) noexcept;
    [[nodiscard]] RegistryValue<std::size_t> collect_retired() noexcept;
    [[nodiscard]] RegistryJoin
    shutdown() noexcept; // joined only after every retired generation drains
    [[nodiscard]] RegistryValue<std::size_t> retired_count() const noexcept;

  private:
    [[nodiscard]] RegistryStatus publish_impl(std::filesystem::path assembly,
                                              std::filesystem::path shape,
                                              std::filesystem::path strategy, EndpointConfig,
                                              IoPorts) noexcept;
    struct State;
    std::unique_ptr<State> state_;
};
}
