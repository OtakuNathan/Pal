#pragma once
#include <optional>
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
class Operation {
  public:
    virtual FacetReply invoke(Query query) noexcept = 0;
    virtual ~Operation() = default;
};
}
