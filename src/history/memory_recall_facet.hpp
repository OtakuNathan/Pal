#pragma once
#include <optional>
#include <memory>
struct uv_loop_s;
#include <string>
#include <vector>

namespace pal::native_v1::memory::recall {
struct Query {
    std::string provider, mem_ref, level, task_id, view, scope;
    std::vector<std::string> queries, topic_scope;
    std::optional<std::string> kind;
    int limit;
};
struct FacetReply {
    bool accepted{};
    std::string provider, hits, metadata, diagnostic;
};
class Reply {
  public:
    virtual void finish(FacetReply) noexcept = 0;
    virtual ~Reply() = default;
};
class Operation {
  public:
    // Borrowed only for synchronous libuv registration on the FF worker.
    virtual void start(uv_loop_s&, Query, std::unique_ptr<Reply>) noexcept = 0;
    virtual ~Operation() = default;
};
}
