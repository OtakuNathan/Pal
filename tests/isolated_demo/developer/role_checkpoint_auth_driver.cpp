#include "role_checkpoint_auth.hpp"
#include <cassert>
#include <iostream>

int main(int argc, char** argv) {
  namespace auth = pal::native_v1::history::role_checkpoint_auth;
  using Json = pal::native_v1::ir::Json;
  if(argc == 1) {
    auto refused = auth::authenticate("", "{}");
    assert(refused.code == auth::Code::invalid_envelope && refused.plaintext.empty());
    return 0;
  }
  if(argc != 2) return 2;
  std::string envelope;
  if(!std::getline(std::cin, envelope)) return 2;
  auto result = auth::authenticate(argv[1], std::move(envelope));
  std::cout << Json{{"code", static_cast<unsigned>(result.code)}, {"plaintext", std::move(result.plaintext)}, {"field", std::move(result.field)}}.dump()
            << '\n';
  return 0;
}
