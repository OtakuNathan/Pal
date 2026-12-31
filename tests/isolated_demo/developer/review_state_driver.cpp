#include "review_presentation.hpp"
#ifdef PAL_NATIVE_REVIEW_BATCH_DIGEST
#include "review_request_batch.hpp"
#endif
#include <cassert>

#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) && (defined(__EXCEPTIONS) || defined(_CPPUNWIND))
#error Native review state requires exception-disabled compilation
#endif

using namespace pal::native_v1::memory::review_state;
int main() {
  auto initial = create(
      "batch", "provider", R"({"normalization_diagnostics":["source"]})", R"({"endpoint_id":"local","reply_target":{}})",
      R"([null,{"kind":"FACT","title":"title","summary":"body","source_excerpt":"excerpt"},{"kind":"fact","title":"two","summary":"body","source_excerpt":"source"}])",
      false);
  assert(initial.code == Code::ok);
  auto state = decode(initial.state);
  assert(state && state->phase == S::Reviewing && state->revision == 1 && state->value.at("drafts").size() == 2);
  assert(state->value.at("diagnostics").dump() == R"(["memory_candidates[0]:invalid_object","source"])");
  assert(check_owner({{true, "local", "chat", "thread", "", false}, {true, "local", "chat", "thread", "new", true}}).code == Code::ok);
  assert(check_owner({{true, "local", "chat", "thread", "old", true}, {true, "local", "chat", "thread", "new", true}}).code == Code::refused);
  assert(apply(initial.state, {"0", "accept", "c1", ""}).code == Code::refused);
  assert(apply(initial.state, {"1", "submit", "", ""}).code == Code::refused);
  auto one = apply(initial.state, {"1", "accept", "c1", ""});
  assert(one.code == Code::ok);
  auto edited = apply(one.state, {"2", "save", "c1", "topics",
                                  " a\r\na\xe2\x80\xa8"
                                  "中文\xc2\x85"
                                  "b\x1c"
                                  " b"});
  auto edit = decode(edited.state);
  assert(edit && edit->revision == 3 && edit->value.at("drafts").at(0).at("decision") == "pending");
  assert(edit->value.at("drafts").at(0).at("content").at("topics").dump() == R"(["a","中文","b"])");
  auto again = apply(edited.state, {"3", "accept", "c1", ""});
  auto marked = apply(again.state, {"4", "skip", "c2", ""});
  auto projected = requests(marked.state, "");
  assert(projected.code == Code::ok);
#ifdef PAL_NATIVE_REVIEW_BATCH_DIGEST
  auto batch = request_batch(marked.state, "");
  assert(batch.code == Code::ok && batch.requests == projected.state && digest_string(batch.digest));
  assert(!batch.requires_source_validation && batch.source_refs.empty());
  auto canonical = pal::native_v1::persistence::legacy_display::canonical_json(R"({"z":-0.0,"a":123456789012345678901234567890,"😀":1e-7})");
  assert(canonical && *canonical == R"({"a":123456789012345678901234567890,"z":-0.0,"😀":1e-07})");
  assert(!pal::native_v1::persistence::legacy_display::canonical_json("{"));
  // Duplicate keys keep their first position, even when a later value
  // replaces an entire subtree or uses a different lexical spelling.
  namespace display = pal::native_v1::persistence::legacy_display;
  auto replaced = display::display(R"({"z":{"a":1},"a":-0,"\u007a":[1,2],"z":"新"})");
  assert(replaced && *replaced == "{'z': '新', 'a': 0}");
  auto nested = display::canonical_json(R"({"a":[1,2],"a":{"b":[],"b":true}})");
  assert(nested && *nested == R"({"a":{"b":true}})");
  assert(!display::canonical_json(R"({"a":1,"a":[})"));
  assert(!display::display(R"({"a":"\ud800"})"));
  auto wide = create("wide", "provider",
                     R"({"task_id":"task","opaque":{"n":123456789012345678901234567890},"source_dependencies":null,"memory_refs":["fact:a","fact:b"]})",
                     R"({"endpoint_id":"local","reply_target":{}})", R"([{"kind":"fact","title":"one","summary":"body","source_excerpt":"source"}])", false);
  assert(wide.code == Code::ok);
  auto accepted = apply(wide.state, {"1", "accept", "c1", ""});
  auto decoded = decode(accepted.state);
  assert(decoded && decoded->source_json.find("123456789012345678901234567890") != std::string::npos);
  auto wide_batch = request_batch(accepted.state, "task");
  assert(wide_batch.code == Code::ok && wide_batch.requests.find("123456789012345678901234567890") != std::string::npos);
  assert(wide_batch.requires_source_validation && wide_batch.source_refs == std::vector<std::string>({"fact:a", "fact:b"}));
  assert(request_batch(accepted.state, "other").code == Code::malformed);
  for(auto source : {R"({"source_kind":"bunshin"})", R"({"source_kind":"alternate","workflow_id":"w","source_dependencies":{}})"}) {
    auto unbound = create("batch", "provider", source, R"({"endpoint_id":"local","reply_target":{}})",
                          R"([{"kind":"fact","task_id":"candidate","title":"one","summary":"body","source_excerpt":"source"}])", false);
    assert(unbound.code == Code::ok);
    auto chosen = apply(unbound.state, {"1", "accept", "c1", ""});
    assert(chosen.code == Code::ok && request_batch(chosen.state, "").code == Code::refused);
  }
  auto wide_authorized = submit(accepted.state, {"2", "submit", "", ""}, 1, wide_batch.digest);
  auto wide_finished = finish(wide_authorized.state, R"(["ref"])", R"({"metadata":{"n":123456789012345678901234567890}})");
  assert(wide_finished.code == Code::ok);
  auto wide_reloaded = decode(wide_finished.state);
  assert(wide_reloaded && wide_reloaded->provider_result_json &&
         wide_reloaded->provider_result_json->find("123456789012345678901234567890") != std::string::npos);
  auto wide_resumed = resume(wide_finished.state, R"({"endpoint_id":"local","reply_target":{}})");
  assert(wide_resumed.code == Code::ok && wide_resumed.state.find("123456789012345678901234567890") != std::string::npos);

  assert(create("wide", "provider", R"({"nested":{"k":1,"k":2}})", "{}", "[]", false).code == Code::malformed);

#endif
  auto rows = parsed(projected.state);
  assert(rows && rows->size() == 1 && rows->at(0).at("mutation_id") == "batch:c1");
  assert(rows->at(0).at("scope") == "system" && rows->at(0).at("task_id").is_null());
  assert(rows->at(0).at("payload").at("user_edited") == true);
  assert(requests(marked.state, "false-binding").code == Code::malformed);
  OwnerIdentity owner{true, "local", "chat", "", "user", true};
  OwnerIdentity other{true, "local", "chat", "", "other", true};
  auto pending = select_pending({owner, {{true, owner}, {false, other}, {false, owner}}});
  assert(pending.code == Code::ok && pending.state == "2");
  assert(select_pending({owner, {{true, owner}, {false, other}}}).code == Code::refused);
  auto prepared = apply(marked.state, {"5", "submit", "", ""});
  assert(prepared.code == Code::ok && prepared.submit && prepared.state == marked.state);
  std::string digest(64, 'a');
  assert(submit(marked.state, {"4", "submit", "", ""}, 1, digest).code == Code::refused);
  assert(submit(marked.state, {"5", "submit", "", ""}, 0, "").code == Code::malformed);
  auto authorized = submit(marked.state, {"5", "submit", "", ""}, 1, digest);
  auto auth = decode(authorized.state);
  assert(auth && auth->phase == S::Authorized && auth->revision == 6 && auth->value.at("authorization") == digest);
  assert(check_submission(authorized.state, digest).code == Code::ok);
  assert(check_submission(authorized.state, std::string(64, 'b')).code == Code::refused);
  assert(check_submission(marked.state, digest).code == Code::refused);
  auto failed = fail(authorized.state, "provider failed", R"({"status":"error"})");
  auto failed_state = decode(failed.state);
  assert(failed_state && failed_state->phase == S::Failed && failed_state->revision == 7 && failed_state->value.at("authorization") == digest);
  auto cleared = apply(failed.state, {"7", "save", "c1", "title", "new"});
  auto cleared_state = decode(cleared.state);
  assert(cleared_state && cleared_state->phase == S::Reviewing && cleared_state->value.at("authorization") == "");
  assert(finish(cleared.state, R"(["id"])", "null").code == Code::malformed);
  assert(should_reconcile(failed.state).state == "true");
  assert(should_reconcile(initial.state).state == "false");
  assert(matches_provider(failed.state, "provider", true).state == "true");
  assert(matches_provider(failed.state, "provider", false).state == "false");
  assert(matches_provider(failed.state, "replacement", true).state == "false");
  assert(reconcile(failed.state, digest, std::string(64, 'b'), "invalid").code == Code::refused);
  assert(reconcile(failed.state, digest, digest, "invalid").code == Code::malformed);
  auto completed = reconcile(failed.state, digest, digest, R"(["id"])");
  auto review_panel = project_panel(initial.state, {"overview", "", "", "", "", "", false, true});
  auto panel = parsed(review_panel.state);
  assert(panel && panel->at("mode") == "interactive_open" && panel->at("items").size() == 1);
  assert(panel->at("items").at(0).at("buttons").at(0).at(0).at("decision") == "accept");
  auto end_panel = parsed(project_panel(completed.state, {"overview", "", "", "", "", "", false, true}).state);
  assert(end_panel && end_panel->at("mode") == "reply" && end_panel->at("buttons").empty());
  auto done = decode(completed.state);
  assert(done && done->phase == S::Completed && done->revision == 8 && done->value.at("drafts").empty());
  assert(done->value.at("result").dump() == R"({"references":["id"],"accepted":1,"skipped":1})");
  assert(apply(completed.state, {"0", "accept", "c1", ""}).state == completed.state);
  auto resumed = decode(resume(completed.state, R"({"endpoint_id":"local","reply_target":{"session_id":"new"}})").state);
  assert(resumed && resumed->phase == S::Completed && resumed->revision == 9);

  auto first_skip = apply(initial.state, {"1", "skip", "c1", ""});
  auto skipped = apply(first_skip.state, {"2", "skip", "c2", ""});
  auto empty = decode(submit(skipped.state, {"3", "submit", "", ""}, 0, "").state);
  assert(empty && empty->phase == S::Completed && empty->revision == 5);
  assert(empty->value.at("result").at("skipped") == 2);
  assert(apply("{}", {"1", "view", "", ""}).code == Code::malformed);
}
