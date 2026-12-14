// These methods only transfer owning values through the retained native slots.
// They never wait for the owner or invoke Python; Portal keeps the GIL so one
// Python pending object publishes each completion turn before another enters.
file_execution::Submission file_registry_submit(file_execution::Request request) noexcept { return lane_.file_registry_submit(std::move(request)); }
logical::Receipt<file_execution::Output> file_registry_take(file_execution::Ticket ticket) noexcept { return lane_.file_registry_take(ticket); }
logical::Status file_registry_feedback(file_execution::Feedback feedback) noexcept { return lane_.file_registry_feedback(std::move(feedback)); }
