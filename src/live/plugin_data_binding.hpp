#pragma once
#include "../config/plugin_data_lane.hpp"
#include "../config/plugin_dependency.hpp"
#include "../config/plugin_registration.hpp"
#include "../config/plugin_membership.hpp"
#include "../config/plugin_cleanup.hpp"
#include "../config/plugin_attach.hpp"
#include "../config/plugin_batch.hpp"
#include "../config/plugin_management.hpp"
#include "../config/plugin_retirement.hpp"
#include "../config/plugin_scope_cleanup.hpp"
#include "../config/plugin_scope_rollback.hpp"
#include "../config/plugin_publication.hpp"
#include <Python.h>

namespace portal::pal_live {
class PluginAttach {
    using Value = ::pal::native_v1::config::plugin_attach::Owner;
    using Step = ::pal::native_v1::config::plugin_attach::Step;
    using Code = ::pal::native_v1::config::plugin_attach::Code;
    using Number = ::pal::native_v1::config::plugin_attach::Number;
    Value owner_;
    bool compatible_;

  public:
    explicit PluginAttach(unsigned version) noexcept : compatible_(version == 1) {}
    Step begin(::pal::native_v1::config::plugin_attach::Begin value) {
        return compatible_ ? owner_.begin(std::move(value)) : Step{Code::unavailable};
    }
    Step settle(::pal::native_v1::config::plugin_attach::Settle value) {
        return compatible_ ? owner_.settle(std::move(value)) : Step{Code::unavailable};
    }
    Step observe(Number ticket) const {
        return compatible_ ? owner_.observe(ticket.value) : Step{Code::unavailable};
    }
    Step lookup(Number correlation) const {
        return compatible_ ? owner_.lookup(correlation.value) : Step{Code::unavailable};
    }
    unsigned close(Number ticket) {
        return static_cast<unsigned>(compatible_ ? owner_.close(ticket.value) : Code::unavailable);
    }
    Number active() const noexcept {
        return {owner_.active()};
    }
};

class PluginBatch {
    using Value = ::pal::native_v1::config::plugin_batch::Owner;
    using Step = ::pal::native_v1::config::plugin_batch::Step;
    using Code = ::pal::native_v1::config::plugin_batch::Code;
    using Number = ::pal::native_v1::config::plugin_batch::Number;
    Value owner_;
    bool compatible_;

  public:
    explicit PluginBatch(unsigned version) noexcept : compatible_(version == 1) {}
    Step begin(::pal::native_v1::config::plugin_batch::Begin value) {
        return compatible_ ? owner_.begin(std::move(value)) : Step{Code::unavailable};
    }
    Step settle(::pal::native_v1::config::plugin_batch::Settle value) {
        return compatible_ ? owner_.settle(std::move(value)) : Step{Code::unavailable};
    }
    Step observe(Number ticket) const {
        return compatible_ ? owner_.observe(ticket.value) : Step{Code::unavailable};
    }
    Step lookup(Number correlation) const {
        return compatible_ ? owner_.lookup(correlation.value) : Step{Code::unavailable};
    }
    unsigned close(Number ticket) {
        return static_cast<unsigned>(compatible_ ? owner_.close(ticket.value) : Code::unavailable);
    }
    Number active() const noexcept {
        return {owner_.active()};
    }
};

class PluginManagement {
    using Value = ::pal::native_v1::config::plugin_management::Owner;
    using Step = ::pal::native_v1::config::plugin_management::Step;
    using Code = ::pal::native_v1::config::plugin_management::Code;
    using Number = ::pal::native_v1::config::plugin_management::Number;
    Value owner_;
    bool compatible_;

  public:
    explicit PluginManagement(unsigned version) noexcept : compatible_(version == 1) {}
    Step begin(::pal::native_v1::config::plugin_management::Begin value) {
        return compatible_ ? owner_.begin(std::move(value)) : Step{Code::unavailable};
    }
    Step settle(::pal::native_v1::config::plugin_management::Settle value) {
        return compatible_ ? owner_.settle(std::move(value)) : Step{Code::unavailable};
    }
    Step observe(Number ticket) const {
        return compatible_ ? owner_.observe(ticket.value) : Step{Code::unavailable};
    }
    Step lookup(Number correlation) const {
        return compatible_ ? owner_.lookup(correlation.value) : Step{Code::unavailable};
    }
    unsigned close(Number ticket) {
        return static_cast<unsigned>(compatible_ ? owner_.close(ticket.value) : Code::unavailable);
    }
    Number active() const noexcept {
        return {owner_.active()};
    }
};

class PluginRetirement {
    using Value = ::pal::native_v1::config::plugin_retirement::Owner;
    using Step = ::pal::native_v1::config::plugin_retirement::Step;
    using Code = ::pal::native_v1::config::plugin_retirement::Code;
    using Number = ::pal::native_v1::config::plugin_retirement::Number;
    Value owner_;
    bool compatible_;

  public:
    explicit PluginRetirement(unsigned version) noexcept : compatible_(version == 1) {}
    Step begin(::pal::native_v1::config::plugin_retirement::Begin value) {
        return compatible_ ? owner_.begin(std::move(value)) : Step{Code::unavailable};
    }
    Step settle(::pal::native_v1::config::plugin_retirement::Settle value) {
        return compatible_ ? owner_.settle(std::move(value)) : Step{Code::unavailable};
    }
    Step observe(Number ticket) const {
        return compatible_ ? owner_.observe(ticket.value) : Step{Code::unavailable};
    }
    Step lookup(Number correlation) const {
        return compatible_ ? owner_.lookup(correlation.value) : Step{Code::unavailable};
    }
    unsigned close(Number ticket) {
        return static_cast<unsigned>(compatible_ ? owner_.close(ticket.value) : Code::unavailable);
    }
    Number active() const noexcept {
        return {owner_.active()};
    }
};

class PluginPublication {
    using Value = ::pal::native_v1::config::plugin_publication::Owner;
    using Step = ::pal::native_v1::config::plugin_publication::Step;
    using Code = ::pal::native_v1::config::plugin_publication::Code;
    using Number = ::pal::native_v1::config::plugin_publication::Number;
    Value owner_;
    bool compatible_;

  public:
    explicit PluginPublication(unsigned version) noexcept : compatible_(version == 1) {}
    Step begin(::pal::native_v1::config::plugin_publication::Begin value) {
        return compatible_ ? owner_.begin(std::move(value)) : Step{Code::unavailable};
    }
    Step settle(::pal::native_v1::config::plugin_publication::Settle value) {
        return compatible_ ? owner_.settle(std::move(value)) : Step{Code::unavailable};
    }
    Step observe(Number ticket) const {
        return compatible_ ? owner_.observe(ticket.value) : Step{Code::unavailable};
    }
    Step lookup(Number correlation) const {
        return compatible_ ? owner_.lookup(correlation.value) : Step{Code::unavailable};
    }
    unsigned close(Number ticket) {
        return static_cast<unsigned>(compatible_ ? owner_.close(ticket.value) : Code::unavailable);
    }
    Number active() const noexcept {
        return {owner_.active()};
    }
};

class PluginScopeRollback {
    using Value = ::pal::native_v1::config::plugin_scope_rollback::Owner;
    using Step = ::pal::native_v1::config::plugin_scope_rollback::Step;
    using Code = ::pal::native_v1::config::plugin_scope_rollback::Code;
    using Number = ::pal::native_v1::config::plugin_scope_rollback::Number;
    Value owner_;
    bool compatible_;

  public:
    explicit PluginScopeRollback(unsigned version) noexcept : compatible_(version == 1) {}
    Step begin(::pal::native_v1::config::plugin_scope_rollback::Begin value) {
        return compatible_ ? owner_.begin(std::move(value)) : Step{Code::unavailable};
    }
    Step settle(::pal::native_v1::config::plugin_scope_rollback::Settle value) {
        return compatible_ ? owner_.settle(std::move(value)) : Step{Code::unavailable};
    }
    Step observe(Number ticket) const {
        return compatible_ ? owner_.observe(ticket.value) : Step{Code::unavailable};
    }
    Step lookup(Number correlation) const {
        return compatible_ ? owner_.lookup(correlation.value) : Step{Code::unavailable};
    }
    unsigned close(Number ticket) {
        return static_cast<unsigned>(compatible_ ? owner_.close(ticket.value) : Code::unavailable);
    }
    Number active() const noexcept {
        return {owner_.active()};
    }
};

class PluginScopeCleanup {
    using Owner = ::pal::native_v1::config::plugin_scope_cleanup::Owner;
    using Slot = ::pal::native_v1::config::plugin_scope_cleanup::Slot;
    using View = ::pal::native_v1::config::plugin_scope_cleanup::View;
    using Claim = ::pal::native_v1::config::plugin_scope_cleanup::Claim;
    using Settlement = ::pal::native_v1::config::plugin_scope_cleanup::Settlement;
    using Number = ::pal::native_v1::config::plugin_scope_cleanup::Number;
    using Code = ::pal::native_v1::config::plugin_scope_cleanup::Code;
    Owner owner_;
    bool compatible_;

  public:
    explicit PluginScopeCleanup(unsigned version) noexcept : compatible_(version == 1) {}
    Slot head() const {
        return compatible_ ? owner_.head() : Slot{Code::unavailable};
    }
    Slot lookup(Number token) const {
        return compatible_ ? owner_.lookup(token.value) : Slot{Code::unavailable};
    }
    View read() const {
        return compatible_ ? owner_.read() : View{Code::unavailable};
    }
    Slot push(Number token) {
        return compatible_ ? owner_.push(token.value) : Slot{Code::unavailable};
    }
    Slot begin(Claim claim) {
        return compatible_ ? owner_.begin(claim) : Slot{Code::unavailable};
    }
    Slot settle(Settlement value) {
        return compatible_ ? owner_.settle(std::move(value)) : Slot{Code::unavailable};
    }
    Slot settlement(Claim claim) const {
        return compatible_ ? owner_.settlement(claim) : Slot{Code::unavailable};
    }
};

class PluginCleanup {
    using Value = ::pal::native_v1::config::plugin_cleanup::Owner;
    using Receipt = ::pal::native_v1::config::plugin_cleanup::Receipt;
    Value owner_;
    bool compatible_;
    Receipt refused() const {
        auto value = owner_.observe();
        value.code = ::pal::native_v1::config::plugin_cleanup::Code::unavailable;
        return value;
    }

  public:
    explicit PluginCleanup(unsigned version) noexcept : compatible_(version == 1) {}
    Receipt observe() const {
        return compatible_ ? owner_.observe() : refused();
    }
    Receipt apply(::pal::native_v1::config::plugin_cleanup::Command value) {
        return compatible_ ? owner_.apply(std::move(value)) : refused();
    }
};

class PluginMembership {
    using Value = ::pal::native_v1::config::plugin_membership::Owner;
    using Receipt = ::pal::native_v1::config::plugin_membership::Receipt;
    using View = ::pal::native_v1::config::plugin_membership::View;
    Value owner_;
    bool compatible_;
    static constexpr auto unavailable =
        ::pal::native_v1::config::plugin_membership::Code::unavailable;

  public:
    explicit PluginMembership(unsigned version) noexcept : compatible_(version == 1) {}
    Receipt lookup(std::string id) const {
        return compatible_ ? owner_.lookup(std::move(id)) : Receipt{unavailable};
    }
    View read() const {
        return compatible_ ? owner_.read() : View{unavailable};
    }
    Receipt claim(::pal::native_v1::config::plugin_membership::Claim value) {
        return compatible_ ? owner_.claim(std::move(value)) : Receipt{unavailable};
    }
    Receipt release(::pal::native_v1::config::plugin_membership::Release value) {
        return compatible_ ? owner_.release(std::move(value)) : Receipt{unavailable};
    }
};

class PluginRegistration {
    using Value = ::pal::native_v1::config::plugin_registration::Owner;
    using Receipt = ::pal::native_v1::config::plugin_registration::Receipt;
    Value owner_;
    bool compatible_;
    Receipt refused() const noexcept {
        return {::pal::native_v1::config::plugin_registration::Code::unavailable,
                owner_.observe().phase, false};
    }

  public:
    explicit PluginRegistration(unsigned version) noexcept : compatible_(version == 1) {}
    Receipt observe() const noexcept {
        return compatible_ ? owner_.observe() : refused();
    }
    Receipt advance(::pal::native_v1::config::plugin_registration::Advance value) noexcept {
        return compatible_ ? owner_.advance(value) : refused();
    }
    Receipt retire(bool owns) noexcept {
        return compatible_ ? owner_.retire(owns) : refused();
    }
};
class PluginData {
    using Lane = ::pal::native_v1::config::plugin_data::Lane;
    struct Unlock {
        PyThreadState* state = PyEval_SaveThread();
        ~Unlock() {
            PyEval_RestoreThread(state);
        }
    };
    std::unique_ptr<Lane> lane_;

  public:
    explicit PluginData(std::string path) {
        Unlock unlock;
        lane_ = std::make_unique<Lane>(std::move(path));
    }
    ::pal::native_v1::config::plugin_dependency::Reply
    graph(::pal::native_v1::config::plugin_dependency::Query value) const {
        Unlock unlock;
        return ::pal::native_v1::config::plugin_dependency::plan(std::move(value));
    }
    ~PluginData() {
        Unlock unlock;
        lane_.reset();
    }
    ::pal::native_v1::config::plugin_data::Status status() const {
        return lane_->status();
    }
    ::pal::native_v1::config::plugin_data::Reply
    apply(::pal::native_v1::config::plugin_data::Command value) {
        Unlock unlock;
        return lane_->apply(std::move(value));
    }
};
}
