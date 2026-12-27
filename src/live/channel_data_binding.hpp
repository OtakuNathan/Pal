#pragma once
#include "../channel/endpoint_data_lane.hpp"
#include <Python.h>
namespace portal::pal_live {
class ChannelData {
    using Lane = ::pal::native_v1::channel::endpoint_data::Lane;
    struct Unlock {
        PyThreadState* state = PyEval_SaveThread();
        ~Unlock() {
            PyEval_RestoreThread(state);
        }
    };
    std::unique_ptr<Lane> lane_;

  public:
    explicit ChannelData(std::string path) {
        Unlock unlock;
        lane_ = std::make_unique<Lane>(std::move(path));
    }
    ~ChannelData() {
        Unlock unlock;
        lane_.reset();
    }
    ::pal::native_v1::channel::endpoint_data::Status status() const {
        return lane_->status();
    }
    ::pal::native_v1::channel::endpoint_data::Reply
    apply(::pal::native_v1::channel::endpoint_data::Command value) {
        Unlock unlock;
        return lane_->apply(std::move(value));
    }
};
}
