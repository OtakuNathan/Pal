#pragma once
#include "host_pin.hpp"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <utility>

namespace pal::native_v1::model {
// Native response payload evidence, not headers, request data, or replay
// authority. Raw bytes stay with the stream; only a failed generation
// transfers a detached immutable tail to the diagnostic consumer.
struct DiagnosticFrame {
    std::uint64_t sequence = 0;
    std::size_t original_bytes = 0;
    bool truncated = false;
    std::string data;
};
struct DiagnosticFrames {
    std::uint64_t total = 0, dropped = 0, truncated = 0;
    std::deque<DiagnosticFrame> frames;
};
using DiagnosticFramesPin = flux_foundry::lite_ptr<DiagnosticFrames const>;

class BoundedDiagnosticFrames {
    static constexpr std::size_t frame_limit = 8192;
    static constexpr std::size_t capacity_limit = 2 * 1024 * 1024;
    static constexpr std::size_t tail_limit = capacity_limit / 8;
    static constexpr std::size_t cost(DiagnosticFrame const* value) noexcept {
        return sizeof(DiagnosticFrame) + value->data.capacity();
    }
    DiagnosticFrames value_;
    std::size_t retained_ = 0;

  public:
    // The response frame has already been consumed by the shape DFA. Take its
    // allocation, not a second JSON representation or a second payload copy.
    void observe(std::string data) {
        DiagnosticFrame frame{value_.total++, data.size(), false, {}};
        if (data.size() > capacity_limit - sizeof(DiagnosticFrame)) {
            frame.truncated = true;
            ++value_.truncated;
            frame.data.assign(data.data() + data.size() - tail_limit, tail_limit);
        } else if (data.capacity() > capacity_limit - sizeof(DiagnosticFrame)) {
            // An oversized lower buffer with a small logical frame must not
            // defeat the retained-capacity bound.
            frame.data.assign(data.data(), data.size());
        } else
            frame.data.assign(transfer::move(data));
        auto extent = cost(&frame);
        if (extent > capacity_limit) {
            ++value_.dropped;
            return;
        }
        while (!value_.frames.empty() &&
               (retained_ > capacity_limit - extent || value_.frames.size() >= frame_limit)) {
            retained_ -= cost(&value_.frames.front());
            value_.frames.pop_front();
            ++value_.dropped;
        }
        retained_ += extent;
        value_.frames.push_back(transfer::move(frame));
    }
    [[nodiscard]] DiagnosticFramesPin detach() && {
        return flux_foundry::make_lite_ptr<DiagnosticFrames const>(std::exchange(value_, {}));
    }
};
}
