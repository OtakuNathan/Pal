#include "layout.hpp"
#include "render.hpp"
#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) && defined(__cpp_exceptions)
#error Prompt layout must compile without exceptions
#endif
using namespace pal::native_v1::prompt;
int main() {
  Layout layout(1);
  auto plan = layout.compile({{{"persona", "developer", "", "", 3, 1000, true, false, false},
                               {"rules", "system", "", "", 1, 1000, true, false, false},
                               {"memory", "user_context", "", "memory_current_summary", 2, 1000, true, false, false},
                               {"task_flow", "runtime_reminder", "", "", 4, 1000, true, false, false}}});
  if(plan.code != Code::ok || plan.blocks.size() != 4 || plan.blocks[0].id != "operating_rules" || plan.blocks[1].id != "persona" ||
     plan.blocks[2].id != "memory_current_summary" || plan.blocks[3].id != "task_flow")
    return 1;
  auto bad = layout.compile({{{"persona", "system", "", "", 3, 1000, true, false, false}}});
  if(bad.code != Code::invalid_target || !bad.blocks.empty()) return 2;
  auto unknown = layout.compile({{{"unknown", "system", "", "", 0, 1000, false, false, false}}});
  if(unknown.code != Code::unknown_section) return 3;
  auto groups = group_blocks({{{"persona", "persona", "one"}, {"persona", "persona", "two"}, {"identity", "identity", "name"}}});
  auto result = render_groups(std::move(groups));
  if(result.code != RenderCode::ok || result.text.find("<pal_defaults key=\"persona\">\none\n</pal_defaults>\n\n<pal_defaults") == std::string::npos) return 4;
  if(render_groups({{{"invalid tag", "data"}}}).code != RenderCode::invalid_tag) return 5;
}
