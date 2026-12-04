#include "host_lane.hpp"
#include <cstdlib>
#include <iostream>
#include <iterator>
#include <source_location>
namespace m = pal::native_v1::model;
namespace ir = pal::native_v1::ir;
void check(bool ok, std::source_location loc = std::source_location::current()) {
  if(!ok) {
    std::cerr << "native model host failed at " << loc.line() << "\n";
    std::abort();
  }
}
m::MountInput mount(std::string image, std::string url) {
  auto assembly = (std::filesystem::path(image).parent_path() / "pal_model_default_assembly.so").string();
  auto strategy = (std::filesystem::path(image).parent_path() / "pal_model_common_strategies.so").string();
  return {std::move(image),         "endpoint", "offline",           std::move(url),     "openai_completion", "scope", "{}", "",
          {{"X-Arbitrary", "one"}}, true,       std::move(assembly), std::move(strategy)};
}
m::HostNumber opened(m::ModelHostLane& host, std::string request, std::string id) {
  auto result = host.generate({{"endpoint", std::move(request), 3000}, std::move(id), false});
  check(std::holds_alternative<m::HostOpened>(result));
  return std::get<m::HostOpened>(result).id;
}
ir::Json finish(m::ModelHostLane& host, m::HostNumber id) {
  for(unsigned i = 0; i < 1000; ++i) {
    auto value = host.next(id).value;
    if(auto* complete = std::get_if<m::Completed>(&value)) {
      auto encoded = ir::encode_response(*complete->response);
      check(std::holds_alternative<ir::Json>(encoded));
      check(std::holds_alternative<m::Joined>(host.close(id)));
      return std::move(std::get<ir::Json>(encoded));
    }
    check(std::holds_alternative<m::Activity>(value));
  }
  std::abort();
}
int main(int argc, char** argv) {
  check(argc == 4);
  std::string request(std::istreambuf_iterator<char>(std::cin), {});
  ir::Json result = ir::Json::array();
  {
    m::ModelHostLane host(8);
    check(bool(host.status()));
    check(bool(host.mount(mount(argv[1], std::string(argv[3]) + "/old/v1")).status));
    auto prior = opened(host, request, "old");
    check(host.mount(mount(argv[2], std::string(argv[3]) + "/wrong/v1")).status.code == m::RegistryCode::abi_mismatch);
    check(bool(host.mount(mount(argv[1], std::string(argv[3]) + "/new/v1")).status));
    auto current = opened(host, request, "new");
    check(prior.value != current.value);
    result.push_back(finish(host, prior));
    result.push_back(finish(host, current));
    check(std::holds_alternative<m::Failure>(host.next(prior).value));
    check(bool(host.shutdown()));
    check(host.mount(mount(argv[1], argv[3])).status.code == m::RegistryCode::closed);
  }
  {
    // A caller abandoning an issued handle still joins its lower stream
    // and retires the trusted image on the FF owner during destruction.
    m::ModelHostLane host(4);
    check(bool(host.status()) && bool(host.mount(mount(argv[1], std::string(argv[3]) + "/abandoned/v1")).status));
    (void)opened(host, request, "abandoned");
  }
  std::cout << result.dump();
}
