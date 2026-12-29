#pragma once
#include "../include/pal_native/transfer.hpp"
#include "facet_file_job.hpp"
#include "../execution/read_window.hpp"

namespace portal::pal_live {
namespace rw = exec::read_window;
using SourceRequests = std::vector<ReadRequest>;
using SourceReceipt = logical::Receipt<read_view::Source>;
using SourcePoll = std::optional<unsigned>;
struct SourceTicket {
    logical::Code code;
    unsigned id = 0;
    int fd = -1;
    bool windowed = false;
};

// Source jobs never borrow the store. Only the scalar Invoke can consume
// a joined source, with its current visibility and original range plan.
class FacetReadWindow {
    struct Slot {
        exec::file_cancellation::Control control = exec::file_cancellation::make();
        ::pal::native_v1::LoopInbox<SourceReceipt> reply;
    };
    std::array<Slot, 4> slots_;
    uv_loop_t loop_{};
    bool initialized_ = false;
    rw::Window gate_;
    std::string batch_;
    unsigned first_, width_, next_ = 0;

  public:
    unsigned ticket = 0;
    FacetReadWindow(rw::Window::Plan plan, std::string batch, unsigned first) noexcept
        : gate_(plan), batch_(::pal::native_v1::transfer::move(batch)), first_(first),
          width_(static_cast<unsigned>(plan.size())) {}
    FacetReadWindow(FacetReadWindow const&) = delete;
    ~FacetReadWindow() {
        if (!initialized_)
            return;
        if (uv_loop_alive(&loop_)) {
            for (unsigned i = 0; i < width_; ++i)
                slots_[i].control->cancel();
            uv_run(&loop_, UV_RUN_DEFAULT);
        }
        exec::file_commit::require(uv_loop_close(&loop_) == 0);
    }
    FileTicket start(SourceRequests inputs, unsigned id) noexcept {
        for (unsigned i = 0; i < width_; ++i)
            if (!slots_[i].control)
                return {logical::Code::allocation_failed};
        if (uv_loop_init(&loop_) != 0)
            return {logical::Code::unavailable};
        initialized_ = true;
        ticket = id;
        for (unsigned i = 0; i < width_; ++i) {
            auto sink = [reply = slots_[i].reply.route()](SourceReceipt value) noexcept {
                reply->send(::pal::native_v1::transfer::move(value));
            };
            inputs[i].speculative = i != 0;
            using Op = read_view::SourceOperation;
            exec::file_backend::start<Op>(&loop_, std::exchange(inputs[i], {}),
                                          exec::file_backend::Receiver<Op, decltype(sink)>{
                                              ::pal::native_v1::transfer::move(sink)},
                                          slots_[i].control);
        }
        return {logical::Code::ok, id, uv_backend_fd(&loop_)};
    }
    SourcePoll poll(bool cancel) noexcept {
        if (cancel && gate_.stop())
            for (unsigned i = 0; i < width_; ++i)
                slots_[i].control->cancel();
        if (uv_run(&loop_, UV_RUN_NOWAIT))
            return {};
        ticket = 0;
        for (unsigned i = 0; i < width_; ++i) {
            auto slot = slots_[i].reply.read();
            if (!slot->result)
                return static_cast<unsigned>(logical::Code::indeterminate);
            if (slot->result->code != logical::Code::ok)
                return static_cast<unsigned>(slot->result->code);
            bool ok = slot->result->value.failure == read_view::Failure::none &&
                      !slot->result->value.deferred_to_invoke;
            if (gate_.receive(i, ok ? rw::Outcome::success : rw::Outcome::failed) ==
                rw::Receipt::invalid)
                return static_cast<unsigned>(logical::Code::indeterminate);
        }
        return static_cast<unsigned>(gate_.discarded() ? logical::Code::closed : logical::Code::ok);
    }
    bool matches(std::string_view batch, unsigned index, ReadRequest const* input) const noexcept {
        if (ticket || batch != batch_ || index < first_ || index - first_ != next_ ||
            next_ >= width_)
            return false;
        auto slot = slots_[next_].reply.read();
        if (!slot->result)
            return false;
        if (slot->result->value.request.session != input->session ||
            slot->result->value.request.file_key != input->file_key ||
            slot->result->value.request.default_offset != input->default_offset ||
            slot->result->value.request.multi != input->multi ||
            slot->result->value.request.blocks.size() != input->blocks.size())
            return false;
        for (std::size_t i = 0; i < input->blocks.size(); ++i)
            if (slot->result->value.request.blocks[i].offset != input->blocks[i].offset ||
                slot->result->value.request.blocks[i].limit != input->blocks[i].limit)
                return false;
        return true;
    }
    SourceReceipt take() noexcept {
        auto claim = gate_.claim();
        if (!claim || claim->index != next_)
            return {logical::Code::indeterminate};
        FilePoll<SourceReceipt> value{slots_[next_].reply.take()};
        // Settlement here is transfer to the scalar read pipeline only.
        // Delivery evidence still requires the resident's distinct L1 ACK.
        if (!value.result ||
            gate_.settle(next_, rw::Delivery::committed) == rw::Settlement::invalid)
            return {logical::Code::indeterminate};
        ++next_;
        return *::pal::native_v1::transfer::move(value).result;
    }
    bool done() const noexcept {
        return gate_.settled();
    }
};
}
