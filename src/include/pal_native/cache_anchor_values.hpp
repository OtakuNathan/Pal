#pragma once
#include "pal_native/model_types.hpp"

namespace pal::native_v1::model::anchor {
// Application envelope facts, not provider policy. The model-facing body is
// retained only by its native RequestRef; never another Python request copy.
struct Context {
    bool transient = false;
    ir::Json metadata = ir::Json::object();
    bool provider_scope = false;
};
struct Candidate {
    std::string endpoint, turn;
    ir::RequestRef request;
    Context context;
};
struct Query {
    std::string scope, endpoint;
    bool confirmed_only = false;
};
struct Selection {
    std::string shell, message_id, dialect, shape;
    ir::FrozenInput prefix;
    ir::ToolBatch tools;
    bool read_confirmed = false, compact_scope_safe = false;
};
using Reply = std::variant<std::monostate, Selection, Failure>;
}
