#include <thread>
#include "layout.hpp"
#include "render.hpp"
#include "user_text.hpp"
#include "surface.hpp"
#include "fragment_registry.hpp"
#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) && defined(__cpp_exceptions)
#error Prompt layout must compile without exceptions
#endif
using namespace pal::native_v1::prompt;
int main() {
    Layout layout(1);
    auto plan = layout.compile(
        {{{"persona", "developer", "", "", 3, 1000, true, false, false},
          {"rules", "system", "", "", 1, 1000, true, false, false},
          {"memory", "user_context", "", "memory_current_summary", 2, 1000, true, false, false},
          {"task_flow", "runtime_reminder", "", "", 4, 1000, true, false, false}}});
    if (plan.code != Code::ok || plan.blocks.size() != 4 ||
        plan.blocks[0].id != "operating_rules" || plan.blocks[1].id != "persona" ||
        plan.blocks[2].id != "memory_current_summary" || plan.blocks[3].id != "task_flow")
        return 1;
    auto ordered =
        layout.compile({{{"identity", "system", "first", "", 20, 1000, true, false, false},
                         {"identity", "system", "second", "", 10, 1000, true, false, false},
                         {"identity", "system", "third", "", 10, 1000, true, false, false},
                         {"runtime", "runtime_reminder", "same", "same", 8, 1, true, false, false},
                         {"runtime", "runtime_reminder", "same", "same", 2, 1, true, false, false},
                         {"", "", "same", "same", 0, 1, true, false, true}}});
    if (ordered.code != Code::ok || ordered.blocks.size() != 6 || ordered.blocks[0].ordinal != 1 ||
        ordered.blocks[1].ordinal != 2 || ordered.blocks[2].ordinal != 0 ||
        ordered.blocks[3].ordinal != 4 || ordered.blocks[4].ordinal != 3 ||
        ordered.blocks[5].ordinal != 5)
        return 60;
    auto refused_order =
        layout.compile({{{"unknown", "system", "", "", 20, 1000, true, false, false},
                         {"persona", "system", "", "", 10, 1000, true, false, false}}});
    if (refused_order.code != Code::invalid_target || refused_order.ordinal != 1 ||
        !refused_order.blocks.empty())
        return 61;
    auto developer =
        layout.compile({{{"persona", "developer", "same", "", 0, 1000, true, false, false},
                         {"persona", "developer", "same", "", 10, 1000, true, false, false},
                         {"persona", "developer", "same", "", -1, 1000, true, false, false}}});
    if (developer.code != Code::ok || developer.blocks.size() != 3 ||
        developer.blocks[0].ordinal != 2 || developer.blocks[1].ordinal != 1 ||
        developer.blocks[2].ordinal != 0)
        return 62;
    auto bad = layout.compile({{{"persona", "system", "", "", 3, 1000, true, false, false}}});
    if (bad.code != Code::invalid_target || !bad.blocks.empty())
        return 2;
    auto unknown = layout.compile({{{"unknown", "system", "", "", 0, 1000, false, false, false}}});
    if (unknown.code != Code::unknown_section)
        return 3;
    auto groups = group_blocks({{{"persona", "persona", "one"},
                                 {"persona", "persona", "two"},
                                 {"identity", "identity", "name"}}});
    auto result = render_groups(std::move(groups));
    if (result.code != RenderCode::ok ||
        result.text.find("<pal_defaults key=\"persona\">\none\n</pal_defaults>\n\n<pal_defaults") ==
            std::string::npos)
        return 4;
    if (render_groups({{{"invalid tag", "data"}}}).code != RenderCode::invalid_tag)
        return 5;
    auto surface = plan_surface(
        {true,
         {{Region::developer, "persona", "persona", "identity", "", false},
          {Region::developer, "tool_routing", "routing", "tools", "", false},
          {Region::user, "l1_recent_context_call", "old", "memory", "", false},
          {Region::user, "reference", "Ref", "plugin", "", false},
          {Region::reminder, "checklist", "Check", "module", "checklist", true},
          {Region::reminder, "memory_guide", "Guide", "memory", "memory_guide", false}}});
    if (surface.code != Code::ok || surface.entries.size() != 3 ||
        surface.entries[0].ordinal != 1 ||
        surface.entries[0].key != "instruction:tools:tool_routing:routing" ||
        surface.entries[1].kind != CandidateKind::reference || surface.entries[1].ordinal != 3 ||
        surface.entries[2].reminder_tag != "memory_guidance" || surface.entries[2].ordinal != 5)
        return 6;
    auto unordered = plan_surface({false,
                                   {{Region::reminder, "one", "", "", "one", false},
                                    {Region::developer, "persona", "", "", "", false}}});
    if (unordered.code != Code::invalid_manifest || unordered.ordinal != 1 ||
        !unordered.entries.empty())
        return 7;
    auto combined = compile_surface(
        layout,
        {{{{"task_flow", "runtime_reminder", "flow", "", 5, 3, true, false, false},
           {"persona", "developer", "persona", "", 1, 1000, true, false, false},
           {"artifact", "user_context", "ref", "artifact-ref", 2, 1000, true, false, false}}},
         {{"core", "", false, false},
          {"identity", "", false, false},
          {"artifact", "artifact-ref", true, false}},
         true});
    if (combined.layout.code != Code::ok || combined.surface.code != Code::ok ||
        combined.surface.entries.size() != 2 || combined.surface.entries[0].ordinal != 1 ||
        combined.surface.entries[0].key != "reference:artifact:artifact-ref:ref" ||
        combined.surface.entries[1].ordinal != 2 ||
        combined.surface.entries[1].reminder_tag != "task_flow")
        return 8;
    if (compile_surface(
            layout, {{{{"persona", "developer", "", "", 1, 1000, true, false, false}}}, {}, false})
            .layout.code != Code::invalid_manifest)
        return 9;
    if (render_runtime_reminder("\t中文\n", "__a💡/b__") !=
        "<runtime_reminder priority=\"a_b\">\n中文\n</runtime_reminder>")
        return 10;
    if (!render_runtime_reminder("　\t", "high").empty())
        return 11;
    auto context =
        render_context_text({"  Title", "body　", "custom💡kind", " update ", true, false, true});
    if (context.parts.size() != 2 ||
        context.parts[0] !=
            "<runtime_context_update kind=\"custom_kind\">\nupdate\n</runtime_context_update>" ||
        context.parts[1] != "<system-reminder>\nTitle:\nbody\n</system-reminder>")
        return 12;
    auto raw = render_context_text({"", "body", "", "", true, true, false});
    if (raw.parts.size() != 1 || raw.parts[0] != "body")
        return 13;
    auto attachment = render_context_text({"Title", "", "", "", false, false, true});
    if (attachment.parts.size() != 1 ||
        attachment.parts[0] !=
            "<system-reminder>\nTitle: attached artifact content is included.\n</system-reminder>")
        return 14;
    auto normalized = normalize_user_text({{{true, std::string("  中文　")},
                                            {true, std::string("　body  ")},
                                            {true, UserTextParts{std::size_t(3)}},
                                            {false, std::string("opaque barrier")},
                                            {true, std::string("　")},
                                            {true, std::string("ignored")}}});
    if (normalized.groups.size() != 3 || normalized.groups[0].count != 3 ||
        normalized.groups[1].count != 1 || normalized.groups[1].merged ||
        normalized.groups[2].count != 2 ||
        std::get<std::string>(*normalized.groups[2].merged) != "　")
        return 15;
    auto parts = std::get<UserTextParts>(*normalized.groups[0].merged);
    if (parts.size() != 2 || std::get<std::string>(parts[0]) != "  中文\n\nbody  " ||
        std::get<std::size_t>(parts[1]) != 3)
        return 16;
    using RegistryCode = fragments::Code;
    fragments::Registry registry(1);
    if (registry.insert("a", "m").code != RegistryCode::ok ||
        registry.insert("b", "n").code != RegistryCode::ok ||
        registry.insert("c", "m").code != RegistryCode::ok)
        return 17;
    auto duplicate = registry.insert("a", "other");
    if (duplicate.code != RegistryCode::duplicate || duplicate.owner != "m")
        return 18;
    auto view = registry.read();
    if (view.code != RegistryCode::ok || view.entries.size() != 3 ||
        view.entries[0].provider != "a" || view.entries[1].provider != "b" ||
        view.entries[2].provider != "c")
        return 19;
    if (registry.remove("b").removed != std::vector<std::string>{"b"} ||
        registry.read().modules.size() != 2)
        return 20;
    if (registry.insert("b", "n").code != RegistryCode::ok ||
        registry.remove_module("m").removed != std::vector<std::string>({"a", "c"}))
        return 21;
    if (registry.remove_module("missing").removed.size() || registry.read().entries.size() != 1)
        return 22;
    if (fragments::Registry(2).read().code != RegistryCode::invalid_version)
        return 23;
    bool refused = false;
    std::thread foreign(
        [&] { refused = registry.insert("foreign", "n").code == RegistryCode::wrong_owner; });
    foreign.join();
    if (!refused || registry.read().entries.size() != 1 ||
        registry.read().entries[0].provider != "b")
        return 24;
    SurfaceCompileInput l1source{
        {{{"runtime", "runtime_reminder", "state", "state", 5, 1, true, false, false},
          {"persona", "developer", "persona", "", 1, 1000, true, false, false},
          {"rules", "system", "rules", "", 1, 1000, true, false, false}}},
        {{"state", "state", true, true},
         {"identity", "", false, false},
         {"core", "", false, false}},
        false};
    auto cold =
        compile_l1_surface(layout, {l1source, {"state body", "persona body", "rules body"}, true});
    if (cold.base.layout.code != Code::ok || cold.base.surface.code != Code::ok ||
        cold.sections[0] != std::vector<std::string>{"operating_rules"} ||
        cold.sections[1] != std::vector<std::string>{"persona"} || !cold.sections[3].empty() ||
        cold.history_states.size() != 1 || cold.history_states[0].ordinal != 0 ||
        cold.history_states[0].id != "state" || cold.instructions[0].values.size() != 1 ||
        cold.instructions[1].values.size() != 1 ||
        cold.instructions[0].values[0].body != "rules body" ||
        cold.instructions[1].values[0].body !=
            "<pal_defaults key=\"persona\">\npersona body\n</pal_defaults>")
        return 25;
    auto warm = compile_l1_surface(layout, {l1source, {}, false});
    if (warm.base.layout.code != Code::ok || warm.sections != cold.sections ||
        warm.history_states.size() != 1 || !warm.instructions[0].values.empty() ||
        !warm.instructions[1].values.empty())
        return 26;
    if (compile_l1_surface(layout, {l1source, {"one"}, true}).base.layout.code !=
            Code::invalid_manifest ||
        compile_l1_surface(layout, {l1source, {"one"}, false}).base.layout.code !=
            Code::invalid_manifest)
        return 27;
}
