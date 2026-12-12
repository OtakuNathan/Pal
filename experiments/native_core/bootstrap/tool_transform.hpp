#pragma once
#include <string>

namespace pal::native_v1::bootstrap {
// A single history-free text transformation. The plugin cannot select
// an endpoint, a history scope, tools, credentials or continuation state.
struct ToolTransform {
  std::string instruction, source;
};
struct ToolTransformResult {
  bool completed;
  std::string text;
};
}
