#pragma once
#include "pal_native/transfer.hpp"
#include <cstdlib>
#include <lease/lease.hpp>
#include <string>
#include <string_view>
#include <vector>

namespace pal::native_v1::plugins::bunshin {
// The installed workflow implementation owns its Python entry points. None of
// these names or module arguments are supplied by a role pack or a proposal.
class RoleImage final {
  static std::vector<std::string> command(std::string name, std::string module, std::string lib, std::string site) {
    auto script = "import sys,runpy,os;sys.path[:0]=sys.argv[1:];sys.argv=['" + name +
                  "'];os.set_inheritable(3,False);os.set_inheritable(4,False);runpy.run_module('" + module + "',run_name='__main__')";
    return {"-I", "-B", "-c", transfer::move(script), transfer::move(lib), transfer::move(site)};
  }

public:
  static constexpr char review_facade[] = "pal.bunshin.native_memory_source_facade";
  static bool sandboxed() noexcept {
    auto* value = std::getenv("PAL_BUNSHIN_SANDBOXED");
    return value && std::string_view(value) == "1";
  }
  static void assignment_environment(lease::access::exclusive_access<std::vector<std::string>> environment) {
    for(auto key : {"PAL_BUNSHIN_SANDBOXED", "PAL_BUNSHIN_RUNTIME_ROOT", "PAL_BUNSHIN_ROLE_ASSIGNMENT_TOKEN", "PAL_BUNSHIN_WEB_BROKER", "PATH", "HOME",
                    "TMPDIR", "GIT_AUTHOR_NAME", "GIT_AUTHOR_EMAIL", "GIT_COMMITTER_NAME", "GIT_COMMITTER_EMAIL"})
      if(auto* value = std::getenv(key)) environment->emplace_back(std::string(key) + "=" + value);
  }
  static std::string assignment_source(std::string site) { return site + "/pal/bunshin/sidecar.py"; }
  static std::vector<std::string> assignment(std::string lib, std::string site) {
    return command("sidecar", "pal.bunshin.sidecar", transfer::move(lib), transfer::move(site));
  }
  static std::vector<std::string> model_access(std::string lib, std::string site) {
    return command("model-access", "pal.bunshin.role_authority", transfer::move(lib), transfer::move(site));
  }
};
}
