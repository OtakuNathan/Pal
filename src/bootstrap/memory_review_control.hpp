#pragma once
#include "local_resident_text.hpp"
#include "review_provider.hpp"
#include "loop_work.hpp"

namespace pal::native_v1::bootstrap {
enum class CommitCode { complete, rejected, unavailable, uncertain };
struct CommitReply {
    CommitCode code;
    std::string text;
};
namespace review_work {
enum class OpenCode { ok, unavailable, refused, storage, malformed };
struct OpenResult {
    OpenCode code;
    std::string text;
    std::optional<channel::InteractiveCard> card{};
    std::optional<ReviewBinding> binding{};
    std::optional<CommitReply> commit{};
};
using Slot = loop_work::Slot<OpenResult>;
using Port = loop_work::Port<OpenResult>;
}
using CommitDone = std::function<void(CommitReply)>;
Enqueue run_authorized_commit(loop_work::QueuePort, review_work::Port, std::string root,
                              std::string batch, std::unique_ptr<ReviewProviderOperation>,
                              std::unique_ptr<ReviewSourceOperation>, CommitDone) noexcept;
// The explicit human control sends one owning route and exact batch
// selection to the Memory Review owner. No model/tool caller has this port.
Enqueue run_memory_review(loop_work::QueuePort, review_work::Port, std::string root, ReviewRequest,
                          channel::UserRoute, std::unique_ptr<ReviewProviderOperation>,
                          std::unique_ptr<ReviewSourceOperation>, LocalReviewDone) noexcept;
}
