#pragma once
#include "../include/pal_native/completion_port.hpp"
#include "../include/pal_native/submission_port.hpp"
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
using Reply = port::Completion<FacetReply>;
// The loop is borrowed for synchronous registration on the FF worker.
using Operation = port::Submission<uv_loop_s*, Query, port::Owner<Reply>>;
}
