#include "visibility.hpp"
#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) && defined(__cpp_exceptions)
#error History facts must compile without exceptions
#endif
namespace v = pal::native_v1::history::visibility;
namespace ir = pal::native_v1::ir;
int main() {
    std::vector<ir::Message> messages(6);
    messages[0].message_id = "user";
    messages[1].message_id = "summary";
    messages[1].semantic_kind = "runtime_context_summary";
    messages[2].message_id = "old_instruction";
    messages[2].role = ir::Role::developer;
    messages[2].semantic_kind = "pal_prompt_context";
    messages[2].owner.context.fields = {{ir::ContextField::authored, true},
                                        {ir::ContextField::scope_turn, std::string{}}};
    auto projected_owner = ir::projected_context_owner(&messages[2]);
    if (!projected_owner.context.fields.empty() || !projected_owner.context_projection)
        return 7;
    auto projected = messages[2];
    projected.owner = std::move(projected_owner);
    if (!ir::authored_prompt_context(&projected) || !ir::context_scope_empty(&projected))
        return 8;
    auto exported = ir::Json::object();
    ir::export_context_identity(&exported, &projected.owner.context);
    if (!exported.empty())
        return 9;
    messages[3].message_id = "call";
    messages[3].role = ir::Role::assistant;
    messages[3].parts.emplace_back(ir::ToolCall{"c", "tool", ir::Json::object()});
    messages[4].message_id = "result";
    messages[4].role = ir::Role::tool;
    messages[4].parts.emplace_back(ir::ToolResult{"c", "tool", "result"});
    messages[5].message_id = "hidden";
    ir::Json metadata = ir::Json::object();
    metadata["prompt_context_state"]["excluded"] = ir::Json::array({"hidden"});
    metadata["observation_coverage"]["plugin"]["states"]["state"] = {{"revision", 1},
                                                                     {"message_id", "result"}};
    auto visit = [&](auto fn) {
        for (std::size_t i = 0; i < messages.size(); ++i)
            fn(&messages[i], i);
    };
    auto settled = v::index(&metadata, true, visit);
    if (settled.code != v::Code::ok || settled.messages.size() != 3 ||
        settled.messages[1].position != 3 || settled.results.size() != 1 ||
        settled.results[0].message != "result" || settled.coverage.size() != 1)
        return 1;
    if (v::index(&metadata, false, visit).messages.size() != 4)
        return 2;
    if (v::round_safety(visit).code != v::RoundCode::safe)
        return 3;
    messages[4].state = ir::State::in_progress;
    if (v::round_safety(visit).code != v::RoundCode::in_progress)
        return 4;
    messages[4].state = ir::State::complete;
    messages[4].parts.clear();
    auto unpaired = v::round_safety(visit);
    if (unpaired.code != v::RoundCode::unpaired ||
        unpaired.unpaired != std::vector<std::string>{"c"})
        return 5;
    metadata["prompt_context_state"]["excluded"] = 123;
    if (v::index(&metadata, false, visit).code != v::Code::invalid_context)
        return 6;
}
