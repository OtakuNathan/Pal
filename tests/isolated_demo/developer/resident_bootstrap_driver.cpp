#include "resident_bootstrap.hpp"
#include <cstdio>
#include <string_view>

#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Independent Native composition must be exception-disabled
#endif

int main(int argc, char** argv) {
  using namespace pal::native_v1::bootstrap;
  if(argc != 4 || std::string_view(argv[1]) != "dialogue-resident-socket" || std::string_view(argv[2]) != "--runtime-root" || !argv[3][0]) return 2;
  auto result = run_common_resident(argv[3], {}, [](presentation::Json value) {
    auto text = value.dump(-1, ' ', false, presentation::Json::error_handler_t::replace);
    return std::fputs(text.c_str(), stdout) >= 0 && std::fputc('\n', stdout) != EOF && std::fflush(stdout) == 0;
  });
  return result == ResidentBootstrapCode::clean ? 0 : 1;
}
