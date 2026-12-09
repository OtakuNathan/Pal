#pragma once
#include "../config/plugin_data_lane.hpp"
#include <Python.h>

namespace portal::pal_live {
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
