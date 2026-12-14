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
std::error_code admission_error(Generation const&, bool new_work) noexcept;
void enter(Generation&) noexcept;
void leave(Generation&) noexcept;
struct CallGuard {
    Generation& generation;
    explicit CallGuard(Generation& g) noexcept : generation(g) {
        enter(g);
    }
    ~CallGuard() {
        leave(generation);
    }
};
}
// One Portal-erased invocation plus a native lifetime/admission guard. FF's
// concrete invocation adapter consumes this directly: do not allocate a
// second Portal operation state merely to keep the .so pinned.
template <class R> class BoundInvocation final {
    std::shared_ptr<Generation> generation_;
    std::optional<portal::invocation<R>> call_;
    bool new_work_;
    std::error_code refusal_;

  public:
    using result_type = R;
    BoundInvocation(std::shared_ptr<Generation> generation,
                    std::optional<portal::invocation<R>> call, bool new_work,
                    std::error_code refusal = {}) noexcept
        : generation_(std::move(generation)), call_(std::move(call)), new_work_(new_work),
          refusal_(refusal) {}
    BoundInvocation(BoundInvocation&&) noexcept = default;
    BoundInvocation(BoundInvocation const&) = delete;
    // Member order matters: destroy module-owned invocation before the pin.
    template <class Handler> void start(Handler handler) && {
        if (refusal_) {
            handler(portal::async_result<R>(portal::async_error_tag, refusal_));
            return;
        }
        auto pin = std::move(generation_);
        if (!pin) {
            handler(portal::async_result<R>(portal::async_error_tag,
                                            std::make_error_code(std::errc::operation_canceled)));
            return;
        }
        auto error = detail::admission_error(*pin, new_work_);
        if (error || !call_) {
            call_.reset();
            if (!error)
                error = std::make_error_code(std::errc::operation_canceled);
            handler(portal::async_result<R>(portal::async_error_tag, error));
            return;
        }
        detail::CallGuard guard(*pin);
        auto call = std::move(*call_);
        call_.reset();
        std::move(call).start(
            [pin, handler = std::move(handler)](portal::async_result<R> result) mutable noexcept {
                detail::CallGuard callback_guard(*pin);
                handler(std::move(result));
            });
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
    explicit BoundService(std::shared_ptr<Generation> generation)
        : generation_(std::move(generation)), status_{} {}

  public:
    BoundService() = default;
    explicit operator bool() const noexcept {
        return bool(generation_);
    }
    [[nodiscard]] bool same_generation(BoundService const& other) const noexcept {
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
    std::shared_ptr<Generation> generation_;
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
    [[nodiscard]] RegistryStatus validate_shape_strategy(std::filesystem::path shape,
                                                         std::string shape_id,
                                                         std::filesystem::path strategy,
                                                         std::string strategy_id) const noexcept;
    [[nodiscard]] RegistryValue<BindingPolicy>
    describe_binding(std::filesystem::path, BindingPolicyQuery,
                     std::string expected_identity = {}) const noexcept;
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
