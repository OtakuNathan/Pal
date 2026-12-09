#pragma once
#include "../config/plugin_data_lane.hpp"
#include "../config/plugin_dependency.hpp"
#include "../config/plugin_registration.hpp"
#include "../config/plugin_membership.hpp"
#include "../config/plugin_cleanup.hpp"
#include <Python.h>

namespace portal::pal_live {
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
  Receipt observe() const { return compatible_ ? owner_.observe() : refused(); }
  Receipt apply(::pal::native_v1::config::plugin_cleanup::Command value) { return compatible_ ? owner_.apply(std::move(value)) : refused(); }
};

class PluginMembership {
  using Value = ::pal::native_v1::config::plugin_membership::Owner;
  using Receipt = ::pal::native_v1::config::plugin_membership::Receipt;
  using View = ::pal::native_v1::config::plugin_membership::View;
  Value owner_;
  bool compatible_;
  static constexpr auto unavailable = ::pal::native_v1::config::plugin_membership::Code::unavailable;

public:
  explicit PluginMembership(unsigned version) noexcept : compatible_(version == 1) {}
  Receipt lookup(std::string id) const { return compatible_ ? owner_.lookup(std::move(id)) : Receipt{unavailable}; }
  View read() const { return compatible_ ? owner_.read() : View{unavailable}; }
  Receipt claim(::pal::native_v1::config::plugin_membership::Claim value) { return compatible_ ? owner_.claim(std::move(value)) : Receipt{unavailable}; }
  Receipt release(::pal::native_v1::config::plugin_membership::Release value) { return compatible_ ? owner_.release(std::move(value)) : Receipt{unavailable}; }
};

class PluginRegistration {
  using Value = ::pal::native_v1::config::plugin_registration::Owner;
  using Receipt = ::pal::native_v1::config::plugin_registration::Receipt;
  Value owner_;
  bool compatible_;
  Receipt refused() const noexcept { return {::pal::native_v1::config::plugin_registration::Code::unavailable, owner_.observe().phase, false}; }

public:
  explicit PluginRegistration(unsigned version) noexcept : compatible_(version == 1) {}
  Receipt observe() const noexcept { return compatible_ ? owner_.observe() : refused(); }
  Receipt advance(::pal::native_v1::config::plugin_registration::Advance value) noexcept { return compatible_ ? owner_.advance(value) : refused(); }
  Receipt retire(bool owns) noexcept { return compatible_ ? owner_.retire(owns) : refused(); }
};
class PluginData {
  using Lane = ::pal::native_v1::config::plugin_data::Lane;
  struct Unlock {
    PyThreadState* state = PyEval_SaveThread();
    ~Unlock() { PyEval_RestoreThread(state); }
  };
  std::unique_ptr<Lane> lane_;

public:
  explicit PluginData(std::string path) {
    Unlock unlock;
    lane_ = std::make_unique<Lane>(std::move(path));
  }
  ::pal::native_v1::config::plugin_dependency::Reply graph(::pal::native_v1::config::plugin_dependency::Query value) const {
    Unlock unlock;
    return ::pal::native_v1::config::plugin_dependency::plan(std::move(value));
  }
  ~PluginData() {
    Unlock unlock;
    lane_.reset();
  }
  ::pal::native_v1::config::plugin_data::Status status() const { return lane_->status(); }
  ::pal::native_v1::config::plugin_data::Reply apply(::pal::native_v1::config::plugin_data::Command value) {
    Unlock unlock;
    return lane_->apply(std::move(value));
  }
};
}
