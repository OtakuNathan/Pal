#include "../include/pal_native/transfer.hpp"
#include "../include/pal_native/storage/owner.hpp"
#include "pal_native/model_host_port.hpp"
#include "host_lane.hpp"
#include <new>
#if defined(PAL_NATIVE_REQUIRE_MODEL_LANE_NOEXCEPT) && defined(__cpp_exceptions)
#error "The actual model host lane must compile without exceptions"
#endif

namespace pal::native_v1::model {
class ModelHostPort::Impl {
  public:
    ModelHostLane lane;
    explicit Impl(unsigned capacity) : lane(capacity) {}
};
ModelHostPort::ModelHostPort(unsigned capacity) noexcept
    : impl_(storage::try_owner<Impl>(capacity)) {}
ModelHostPort::~ModelHostPort() = default;
HostInit ModelHostPort::status() const noexcept {
    return impl_ ? impl_->lane.status() : HostInit{HostInitCode::executor, UV_ENOMEM};
}
RegistryJoin ModelHostPort::shutdown() noexcept {
    return impl_ ? impl_->lane.shutdown() : RegistryJoin{{RegistryCode::closed}};
}
budget::Decision settle_budget_count(budget::CountResult result) noexcept {
    return budget::settle_budget(result);
}
namespace {
template <class T> T no_lane() noexcept {
    if constexpr (std::is_same_v<T, MountReply>)
        return {{RegistryCode::closed}};
    else if constexpr (std::is_same_v<T, RegistryStatus>)
        return {RegistryCode::closed};
    else if constexpr (std::is_same_v<T, LeftReceipt>)
        return {LeftCode::stale, "native model host unavailable"};
    else if constexpr (std::is_same_v<T, budget::GenerationBudget> ||
                       std::is_same_v<T, budget::PreparedGeneration>)
        return {budget::Code::closed, "native model host unavailable"};
    else if constexpr (std::is_same_v<T, budget::TerminalUsageReceipt>)
        return {{budget::Code::closed, "native model host unavailable"}};
    else if constexpr (std::is_same_v<T, budget::CountPlan>)
        return {{{budget::Code::closed, "native model host unavailable"}, {}}, {}};
    else if constexpr (std::is_same_v<T, budget::Planned>)
        return {{budget::Code::closed, "native model host unavailable"}, {}};
    else if constexpr (std::is_same_v<T, settings::Reply>)
        return {settings::Code::unavailable};
    else if constexpr (std::is_same_v<T, settings::EffortResolution> ||
                       std::is_same_v<T, settings::EffortBatchResolution> ||
                       std::is_same_v<T, settings::SelectionReceipt> ||
                       std::is_same_v<T, settings::SnapshotReceipt> ||
                       std::is_same_v<T, cache_configuration::Receipt>)
        return {{settings::Code::unavailable}};
    else if constexpr (std::is_same_v<T, GenerationCallReceipt>)
        return {GenerationCallCode::closed};
    else if constexpr (std::is_same_v<T, HostCatalogReceipt> ||
                       std::is_same_v<T, HostCatalogReplayReceipt> ||
                       std::is_same_v<T, HostGenerationPolicyReceipt> ||
                       std::is_same_v<T, HostCatalogueRouteReceipt> ||
                       std::is_same_v<T, HostCatalogueBindingReceipt> ||
                       std::is_same_v<T, HostCatalogueViewReceipt> ||
                       std::is_same_v<T, HostCatalogueCacheReceipt> ||
                       std::is_same_v<T, HostCatalogueReminderReceipt> ||
                       std::is_same_v<T, HostCatalogueMetadataReceipt> ||
                       std::is_same_v<T, HostCatalogueEffortReceipt> ||
                       std::is_same_v<T, HostCatalogueOutputReceipt> ||
                       std::is_same_v<T, HostCatalogueSettingsReceipt> ||
                       std::is_same_v<T, HostCatalogueEffortReadReceipt>)
        return {HostCatalogCode::closed};
    else if constexpr (std::is_same_v<T, HostPersistedCatalogueReceipt>)
        return HostPersistedCatalogueReceipt(HostCatalogReceipt{HostCatalogCode::closed});
    else if constexpr (std::is_same_v<T, HostEndpointPolicyInventory>)
        return {HostEndpointPolicyCode::closed};
    else if constexpr (std::is_same_v<T, HostCatalogueSwitchReceipt>)
        return {{HostCatalogCode::closed}};
    else if constexpr (std::is_same_v<T, HostCataloguePrepared>)
        return {{HostCatalogCode::closed}};
    else if constexpr (std::is_same_v<T, HostSelectionReceipt>)
        return {HostSelectionCode::closed};
    else if constexpr (std::is_same_v<T, usage::Reply>)
        return {usage::Code::unavailable};
    else if constexpr (std::is_same_v<T, endpoints::DeclarationInventory> ||
                       std::is_same_v<T, endpoints::Inventory> ||
                       std::is_same_v<T, endpoints::RevisionInventory>)
        return {settings::Code::unavailable, 0, "native model owner unavailable"};
    else if constexpr (std::is_same_v<T, budget::SwitchAssessmentReply>)
        return {budget::Code::closed, "native model host unavailable"};
    else if constexpr (std::is_same_v<T, budget::Reply>)
        return {budget::Code::closed, "native model host unavailable"};
    else if constexpr (std::is_same_v<T, compact::Step>)
        return {compact::Action::refused, 0, "native compact owner unavailable"};
    else if constexpr (std::is_same_v<T, compact::FailureDisposition>)
        return compact::FailureDisposition::invalid;
    else if constexpr (std::is_same_v<T, keepalive::Receipt>)
        return {keepalive::Code::closed};
    else if constexpr (std::is_same_v<T, reminder::Receipt>)
        return {reminder::Code::closed};
    else if constexpr (std::is_same_v<T, HostCacheLifetimeReply> ||
                       std::is_same_v<T, HostBindingPolicyReply> ||
                       std::is_same_v<T, HostTypedBindingPolicyReply>)
        return {{RegistryCode::closed}};
    else if constexpr (std::is_same_v<T, PollStatus>)
        return {PollCode::unavailable};
    else if constexpr (std::is_same_v<T, PollAdmission> || std::is_same_v<T, PollTaken> ||
                       std::is_same_v<T, ObservedPoll> || std::is_same_v<T, DelayOpened> ||
                       std::is_same_v<T, DelayTaken> || std::is_same_v<T, ModelAsyncOpened> ||
                       std::is_same_v<T, ModelAsyncTaken>)
        return {{PollCode::unavailable}};
    else
        return T(host_failure(FailureKind::unavailable, Extent::not_submitted,
                              "native model host unavailable"));
}
}
#define PAL_HOST_CALL(Name, Result, Argument)                                                      \
    Result ModelHostPort::Name(Argument value) noexcept {                                          \
        return impl_ ? impl_->lane.Name(transfer::move(value)) : no_lane<Result>();                \
    }
#include "pal_native/model_host_port.def"
#undef PAL_HOST_CALL
}
