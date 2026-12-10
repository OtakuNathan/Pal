#include "role_memory_source.hpp"
#include <cassert>
#include <iostream>
int main(int argc, char** argv) {
  namespace guard = pal::native_v1::history::role_memory_source;
  using Json = pal::native_v1::ir::Json;
  if(argc == 1) {
    auto refused = guard::verify("", "{}");
    assert(refused.code == guard::Code::invalid_source);
    return 0;
  }
  if(argc != 2) return 2;
  std::string input;
  if(!std::getline(std::cin, input)) return 2;
  auto receipt = guard::verify(argv[1], std::move(input));
  std::cout << Json{{"code", static_cast<int>(receipt.code)},
                    {"stage", static_cast<int>(receipt.stage)},
                    {"sqlite", receipt.sqlite_code},
                    {"system", receipt.system_code}}
                   .dump()
            << '\n';
  return 0;
}
