#pragma once
#include "memory_swap_work.hpp"

namespace pal::native_v1::bootstrap::swap_work {
class GenerationBackground final {
    struct Impl;
    std::unique_ptr<Impl> impl_;

  public:
    struct Candidate {
        std::string generation;
        memory::publication::ReviewedCandidate evidence;
    };
    struct Unchanged {};
    struct ReviewFailure {
        std::string diagnostic;
        int code = 0;
    };
    using ReviewReply = std::variant<ReviewFailure, Unchanged, Candidate>;
    using ReviewStart = std::function<Enqueue(std::uint64_t)>;
    struct ReviewResult {
        std::variant<ReviewFailure, Unchanged, memory::swap_generation::Result> outcome;
        bool claimed = false, mounted = false, released = false;
        int work_error = 0;
    };
    using ReviewDone = std::function<void(ReviewResult)>;
    struct Review {
        std::string run, source;
        port::Owner<memory::swap_facet::Operation> facet;
        ReviewStart start;
        ReviewDone done;
    };
    using Notice = std::function<void(bool)>;
    using AdmissionDone = std::function<void(Receipt, Notice)>;
    using DeliverNotice = std::function<bool(channel::UserRoute, Notice)>;
    using Claim = std::function<Enqueue(ReceiptSink<ControlClaimReceipt>)>;
    using Release = std::function<Enqueue(ControlLease, ReceiptSink<ControlReleaseDisposition>)>;
    using Ready = std::function<bool()>;
    using Closing = std::function<bool()>;
    using Published = lease::access::shared_access<memory::swap_generation::Result const>;
    using Mount = std::function<bool(Published)>;
    using Final = std::function<void(std::string, std::optional<memory::swap_generation::Result>,
                                     bool, bool, bool)>;
    using Idle = std::function<void()>;
    using SleepObserver = std::function<void(std::string, bool)>;
    using Fatal = std::function<void()>;
    struct Control {
        Claim claim;
        Release release;
        Ready ready;
        Closing closing;
        [[nodiscard]] bool connected() const noexcept {
            return claim && release && ready && closing;
        }
    };
    struct Publication {
        DeliverNotice deliver_notice;
        Mount mount;
        Final final;
    };
    struct Lifecycle {
        Idle idle;
        Fatal fatal;
        SleepObserver observe_sleep;
    };
    GenerationBackground(uv_loop_s*, std::string root, Control, Publication, Lifecycle);
    ~GenerationBackground();
    GenerationBackground(GenerationBackground const&) = delete;
    GenerationBackground& operator=(GenerationBackground const&) = delete;
    bool valid() const noexcept;
    bool busy() const noexcept;
    bool running(std::string_view) const noexcept;
    Enqueue start(Command, std::string id, AdmissionDone) noexcept;
    // Both operations run on the configuration loop. An accepted start owns
    // one ticket until reviewed() joins it, including during shutdown.
    Enqueue schedule_review(Review) noexcept;
    Enqueue reviewed(std::uint64_t ticket, ReviewReply) noexcept;
    Enqueue pause(std::string id, Done) noexcept;
    void stop() noexcept;
};
memory::l3_inventory::Outcome generation_admission_outcome(Receipt);
}
