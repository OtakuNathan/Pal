#include "../../../src/history/revision_archive.hpp"
#include <charconv>
#include "pal_native/stdio_line.hpp"
#include <string_view>
#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Revision archive must compile without exceptions
#endif
int main(int argc, char** argv) {
  using namespace pal::native_v1::memory::revision_archive;
  if(argc != 6) return 2;
  unsigned operation{};
  std::string_view text(argv[2]);
  auto end = text.data() + text.size();
  auto parsed = std::from_chars(text.data(), end, operation);
  if(parsed.ec != std::errc{} || parsed.ptr != end) return 2;
  auto result = run(argv[1], operation, argv[3], argv[4], argv[5]);
  namespace out = pal::native_v1::stdio;
  out::line(stdout, {std::to_string(static_cast<int>(result.stage)), " ", std::to_string(result.system), " ", std::to_string(result.sqlite), " ",
                     std::to_string(result.cleanup), " ", std::to_string(static_cast<int>(result.extent))});
  for(auto row = result.rows.cbegin(); row != result.rows.cend(); ++row) out::line(stdout, {*row});
  return result.stage == Stage::complete ? 0 : 1;
}
