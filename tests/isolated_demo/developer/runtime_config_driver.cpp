#include "pal_native/runtime_config.hpp"
#include <fstream>
#include <unistd.h>
#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) && (defined(__EXCEPTIONS) || defined(_CPPUNWIND))
#error Runtime configuration driver must compile without exceptions
#endif
using namespace pal::native_v1::config;
int main() {
  auto defaults = load_runtime_config("");
  if(defaults.code != LoadCode::missing || defaults.value.max_lines_to_read != 2000 ||
     defaults.value.llm_wait_status_seconds != std::vector<double>({120., 300., 600., 1200.}))
    return 1;
  char path[] = "/tmp/pal-config-XXXXXX";
  auto fd = mkstemp(path);
  if(fd < 0) return 2;
  close(fd);
  struct Cleanup {
    char const* path;
    ~Cleanup() { unlink(path); }
  } cleanup{path};
  {
    std::ofstream output(path);
    output << "[read]\nmax_lines_to_read = \"+1_024\"\n"
              "[budget]\ncontext_margin_factor = 0.07\ndefault_max_result_size_chars = \"bad\"\n"
              "[llm]\nwait_status_seconds = [30,90,-2,30]\n"
              "[memory]\nembedding_ollama_remote_base_url = \"a,b,a\"\n";
  }
  Owner owner(path);
  auto loaded = owner.read();
  if(loaded.code != LoadCode::loaded || loaded.value.max_lines_to_read != 1024 || loaded.value.context_margin_factor != 0.07 ||
     loaded.value.default_max_result_size_chars != 5000 || loaded.value.llm_wait_status_seconds != std::vector<double>({30, 90}) ||
     loaded.value.embedding_ollama_remote_base_urls != std::vector<std::string>({"a", "b"}) || loaded.diagnostics.size() != 2)
    return 3;
  {
    std::ofstream output(path);
    output << "[budget\ninvalid";
  }
  auto invalid = load_runtime_config(path);
  if(invalid.code != LoadCode::malformed || invalid.line == 0 || invalid.value.max_lines_to_read != 2000) return 4;
  loaded.value.max_lines_to_read = 99;
  auto retained = owner.read();
  if(retained.code != LoadCode::loaded || retained.value.max_lines_to_read != 1024 || retained.diagnostics.size() != 2 ||
     owner.value().max_lines_to_read != 1024)
    return 5;
  Owner second(path);
  if(second.read().code != LoadCode::malformed || second.value().max_lines_to_read != 2000) return 6;
}
