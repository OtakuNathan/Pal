#include "route_scope.hpp"
#include "human_command_protocol.hpp"
#include <cassert>
#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native human control protocol driver requires exceptions disabled
#endif
using namespace pal::native_v1::control;
int main() {
  auto explicit_scope = derive_scope({"endpoint", {{"control_scope_key", "  房间\tA  "}, {"scope_key", "ignored"}}, {{"session_id", "other"}}, {}});
  assert(explicit_scope.code == ScopeCode::ok && explicit_scope.scope == "房间_A");
  auto identity = derive_scope({"  socket A ", {{"session_id", "old"}, {"user_id", "user"}}, {{"session_id", "new"}}, {}});
  assert(identity.code == ScopeCode::ok && identity.scope == "channel:socket_A:session_id=new,user_id=user");
  auto pending = derive_scope({"socket A", {}, {}, {}});
  assert(pending.code == ScopeCode::needs_scalars && pending.scope.empty());
  auto fallback = derive_scope(
      {"socket A",
       {},
       {},
       std::vector<ScopeScalar>{
           {"opaque", "1393796574908163946345982392040522594123776"}, {"茶", "\"\\ud83d\\ude00\""}, {"message_id", "\"ignore\""}, {"flag", "true"}}});
  assert(fallback.code == ScopeCode::ok && fallback.scope == "channel:socket_A:target=47b2bfd4f933310b");
  auto invalid = derive_scope({"endpoint", {}, {}, std::vector<ScopeScalar>{{"x", "1,\"insert\":2"}}});
  assert(invalid.code == ScopeCode::invalid);
  auto no_scalars = derive_scope({"socket A", {}, {}, std::vector<ScopeScalar>{{"request_id", "\"ignored\""}}});
  assert(no_scalars.code == ScopeCode::ok && no_scalars.scope == "channel:socket_A:default");
  auto command = lex_human_event({"slash_command", "channel", " /MODEL@Pal ", "", "", true, {" a b ", "\t", "0"}});
  assert(command.present && command.name == "model" && command.arguments == std::vector<std::string>({"a b", "0"}) &&
         command.raw == "/" + std::string("/MODEL@Pal") + " a b 0");
  auto untrusted = lex_human_event({"slash_command", "bunshin", "", "/model", "", false, {}});
  assert(!untrusted.present);
  auto ordinary = lex_human_event({"user.message", "channel", "", "/model", "", false, {}});
  assert(!ordinary.present);
}
