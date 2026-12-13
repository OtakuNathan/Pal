#pragma once
#include "local_resident_text.hpp"
#include "review_provider.hpp"

namespace pal::native_v1::bootstrap {
enum class CommitCode { complete, rejected, unavailable, uncertain };
struct CommitReply {
    CommitCode code;
    std::string text;
};
using CommitDone = std::function<void(CommitReply)>;
Enqueue run_authorized_commit(uv_loop_s&, std::string root, std::string batch,
                              std::unique_ptr<ReviewProviderOperation>,
                              std::unique_ptr<ReviewSourceOperation>, CommitDone) noexcept;
// The explicit human control sends one owning route and exact batch
// selection to the Memory Review owner. No model/tool caller has this port.
Enqueue run_memory_review(uv_loop_s&, std::string root, ReviewRequest, channel::UserRoute,
                          std::unique_ptr<ReviewProviderOperation>,
                          std::unique_ptr<ReviewSourceOperation>, LocalReviewDone) noexcept;
}
