#include "role_semantic_receipt.hpp"
#include "role_semantic_auxiliary.hpp"
#include "manager_replay_ledger.hpp"
#include "role_replay_proof.hpp"
#include "role_model_identity.hpp"
#include "role_endpoint_admission.hpp"
#include "replay_catalogue.hpp"
#include "role_request_admission.hpp"
#include "role_semantic_metadata.hpp"
#include <cassert>
#include <thread>
#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) && (defined(__EXCEPTIONS) || defined(_CPPUNWIND))
#error role semantic receipt owner must compile without exceptions
#endif
int main() {
    namespace r = pal::native_v1::model::role_semantic;
    using K = r::Kind;
    using C = r::Code;
    r::Owner stream(1, "request");
    assert(stream.observe({K::update, true, "", 0}).code == C::sequence);
    assert(stream.observe({K::retry, true, "root", 0, 500, 2}).code == C::ok);
    assert(stream.observe({K::advice, true}).code == C::advice);
    assert(stream.observe({K::retry, true, "other", 1, 500, 2}).code == C::retry_identity);
    assert(stream.observe({K::retry, true, "root-retry-1", 1, 500, 2}).code == C::ok);
    assert(stream.observe({K::accept, true, "wrong"}).code == C::accept);
    assert(stream.observe({K::accept, true, "root-retry-2"}).identity == "root-retry-2");
    assert(stream.observe({K::accept, true, "root-retry-2"}).code == C::accept);
    assert(stream.observe({K::attempt, true, "not-the-first"}).code == C::attempt);
    assert(stream.observe({K::attempt, true, "root-retry-2"}).code == C::ok);
    assert(stream.observe({K::attempt, true, "root-retry-2"}).code == C::attempt);
    assert(stream.observe({K::update, true, "", 1}).code == C::sequence);
    assert(stream.observe({K::update, true, "", 0, 0, 0, false}).code == C::response);
    assert(stream.observe({K::update, true, "", 0}).code == C::ok);
    assert(stream.observe({K::terminal, true, "", 1}).code == C::ok);
    assert(stream.observe({K::update, true, "", 2}).code == C::sequence);
    assert(stream.finish({{"unknown"}}).code == C::terminal_attempts);
    assert(stream.finish({{"root-retry-2"}}).explicit_attempts);
    assert(stream.finish({{}}).code == C::missing_terminal);
    r::Owner advice(1, "request");
    assert(advice.observe({K::advice, true}).code == C::ok);
    assert(!advice.finish({{}}).explicit_attempts);
    r::Owner other(1, "request");
    r::Code outcome = C::ok;
    std::thread caller([&] { outcome = other.observe({K::accept, true, "a"}).code; });
    caller.join();
    assert(outcome == C::wrong_thread);
    assert(other.finish({{}}).code == C::missing_terminal);
    namespace aux = pal::native_v1::model::role_semantic_aux;
    using A = aux::Kind;
    using AC = aux::Code;
    aux::Owner count(1, static_cast<unsigned>(A::count), "endpoint", "model", "shape");
    assert(count.finish().code == AC::missing);
    assert(count.observe({A::preflight, true, "", "model", ""}).code == AC::count);
    assert(!count.observe({A::started, true}).received);
    assert(count.observe({A::started, true}).code == AC::duplicate);
    assert(count.observe({A::count, false}).code == AC::count);
    assert(count.observe({A::count, true}).received);
    assert(count.observe({A::count, true}).code == AC::duplicate);
    assert(count.finish().received);
    assert(count.finish().code == AC::missing);
    aux::Owner compact(1, static_cast<unsigned>(A::transaction), "endpoint", "model", "shape");
    assert(compact.observe({A::transaction, true, "other", "model", "shape"}).code ==
           AC::changed_endpoint);
    assert(compact.observe({A::transaction, true, "endpoint", "model", "shape"}).received);
    assert(compact.finish().received);
    namespace ledger = pal::native_v1::model::manager_replay;
    using LC = ledger::Code;
    ledger::Owner manager(1, 2);
    assert(manager.seed("a", {{"proof", "proof"}}) == LC::ok);
    assert(manager.seeded("a").value);
    assert(manager.seed("a", {{}}) == LC::duplicate_seed);
    assert(manager.verify("a", {{"proof"}}) == LC::ok);
    assert(manager.verify("b", {{"proof"}}) == LC::missing_proof);
    assert(manager.reserve("request", "a") == LC::ok);
    assert(manager.reserve("request", "b") == LC::duplicate_request);
    assert(manager.retain({{}}) == LC::ok);
    assert(manager.seeded("a").value && manager.stats().active == 1 &&
           manager.stats().requests == 1);
    assert(manager.clear() == LC::active);
    assert(manager.seed("b", {{"another", "third"}}) == LC::capacity);
    assert(!manager.seeded("b").value && manager.stats().proofs == 1);
    assert(manager.remember("b", "another") == LC::ok);
    assert(manager.remember("b", "another") == LC::ok);
    assert(manager.reserve("other", "b") == LC::capacity);
    assert(manager.remember("b", "third") == LC::capacity);
    assert(manager.join("request") == LC::ok);
    assert(manager.join("request") == LC::invalid_join);
    assert(manager.retain({{"a"}}) == LC::ok);
    assert(manager.stats().proofs == 1 && manager.stats().requests == 1 &&
           manager.stats().active == 0);
    assert(manager.reserve("request", "a") == LC::duplicate_request);
    assert(manager.retain({{}}) == LC::ok);
    assert(manager.reserve("request", "b") == LC::ok);
    assert(manager.join("request") == LC::ok);
    auto wrong = LC::ok;
    std::thread outsider([&] { wrong = manager.remember("b", "other"); });
    outsider.join();
    assert(wrong == LC::wrong_thread && manager.stats().proofs == 0);
    assert(manager.clear() == LC::ok && manager.stats().requests == 0);
    namespace proof = pal::native_v1::model::role_replay_proof;
    proof::Writer writer;
    assert(writer.append("{") && writer.string("a") && writer.append(":") &&
           writer.string(std::string_view("quote\" slash\\ tab\t line\n\0\x1f 中文",
                                          sizeof("quote\" slash\\ tab\t line\n\0\x1f 中文") - 1)) &&
           writer.append(",") && writer.string("b") &&
           writer.append(":1267650600228229401496703205376}"));
    auto digest = proof::compile(proof::input(writer.finish(), false));
    assert(digest.code == proof::Code::ok &&
           digest.digest == "9173d8e05067c2228b037d027685ddbf63200e6dfd1060a9d8026f048a9353e2");
    proof::Writer compact_writer;
    assert(compact_writer.append("null"));
    auto compact_proof = proof::compile(proof::input(compact_writer.finish(), true));
    assert(compact_proof.code == proof::Code::ok &&
           compact_proof.digest ==
               "compact:74234e98afe7498fb5daf1f36ac2d78acc339464f950703b8c019892f982b90b");
    namespace metadata = pal::native_v1::model::role_metadata;
    using MC = metadata::Code;
    auto bound = metadata::bind(
        {true, {"unknown", "prompt_cache_scope_id", "turn_id", "model_hooks_already_applied"}});
    assert(bound.code == MC::ok && (bound.request == std::vector<std::size_t>{0, 2}));
    auto projected = metadata::prepare(
        {true,
         "bunshin:fixture",
         "endpoint",
         {true, {"turn_id", "cache_policy_selection", "bunshin_run_id", "purpose"}},
         {{true, {"_pal_input_id", "external", "retry_note"}}, {true, {"recovery_of"}}}});
    assert(projected.code == MC::ok && (projected.request == std::vector<std::size_t>{0, 3}));
    assert((projected.messages == std::vector<std::vector<std::size_t>>{{1}, {}}));
    assert(projected.overrides.size() == 4 && projected.overrides[0].second == "bunshin:fixture" &&
           projected.overrides[2].second == "endpoint" && projected.overrides[3].second == "none");
    auto denied =
        metadata::prepare({true, "bunshin:fixture", "endpoint", {true, {"purpose", "unknown"}}});
    assert(denied.code == MC::unknown_request_field && denied.request.empty() &&
           denied.messages.empty() && denied.overrides.empty());
    assert(metadata::prepare({true, "pal:resident", "endpoint", {true, {"purpose"}}}).code ==
           MC::invalid_scope);
    namespace identity = pal::native_v1::model::role_model_identity;
    auto scope = identity::scope(
        {true, U"run\x7f中文😀" + std::u32string(1, 0xdc00), std::u32string(U"\"\\\t\0", 4)});
    assert(scope.code == identity::Code::ok &&
           scope.digest ==
               "bunshin:4e43b8da31f66bde90808cb3dcdab4e537c34f29b5798e507894b995503c09ed");
    assert(identity::scope({false}).code == identity::Code::invalid);
    namespace admission = pal::native_v1::model::role_endpoint_admission;
    using EC = admission::Code;
    std::vector<std::optional<std::u32string>> origin{
        U"模型",        U"openai_response", U"https://example.invalid/v1///",
        U"api_key_ref", U"fixture",         U""};
    auto origin_digest = pal::native_v1::model::route_origin::compile({true, origin});
    assert(origin_digest.code == proof::Code::ok);
    assert(origin_digest.digest ==
           "355e021417f99ce4158e0babf9c24a69652e7dce9848a08616e7088eb93b33d8");
    assert(
        admission::select({true, "new", "old", "", true, {{"new", origin_digest.digest, origin}}})
            .code == EC::ok);
    assert(admission::select(
               {true, "new", "old", "", true, {{"new", origin_digest.digest, origin}, {"old"}}})
               .code == EC::not_allowed);
    assert(admission::select(
               {true,
                "new",
                "old",
                "",
                true,
                {{"new", origin_digest.digest, origin}, {"another", origin_digest.digest, origin}}})
               .code == EC::ambiguous_alias);
    assert(admission::select({true, "new", "", "other", true}).code == EC::active_stale);
    assert(admission::select({true, "new", "new", "", false}).code == EC::unavailable);
    assert(admission::verify({true, "shape", "shape", origin_digest.digest, origin_digest.digest})
               .code == EC::ok);
    assert(admission::verify({true, "wrong", "shape", "", origin_digest.digest}).code ==
           EC::shape_stale);
    assert(admission::verify({true, "shape", "shape", "", origin_digest.digest}).code ==
           EC::fingerprint_stale);
    namespace rpc = pal::native_v1::model::role_request_admission;
    using RC = rpc::Code;
    using RO = rpc::Operation;
    assert(rpc::envelope({true, {U"run_id", U"request"}, true, U"r", U"a", U"r", U"a"}) == RC::ok);
    assert(rpc::envelope({true, {U"unknown"}, true, U"r", U"a", U"r", U"a"}) == RC::unknown_field);
    assert(rpc::envelope({true, {}, true, U"r", U"a", U"r", U"b"}) == RC::attempt);
    auto inputs = rpc::options({true, U"req-1", U"compact", false, false, true, 400});
    assert(inputs.code == RC::ok && inputs.operation == RO::compact && inputs.target == 400);
    assert(rpc::options({true, U"req-1", U"compact", true, false, true, 400}).code ==
           RC::operation_options);
    assert(rpc::options({true, U"req-1", U"compact", false, false, true, UINT64_MAX}).code ==
           RC::operation_options);
    assert(rpc::auxiliary({true, RO::compact, false, false, true, 400, 399}) ==
           RC::compact_capacity);
    assert(rpc::auxiliary({true, RO::count, true, false, false}) == RC::counter);
    assert(rpc::body({true, U"other", U"bound", "100", "ff"}) == RC::model);
    assert(rpc::body({true, U"bound", U"bound", "100000000000000000001",
                      "100000000000000000000"}) == RC::output_budget);
    assert(rpc::body({true, {}, U"bound", "100000000000000000001", {}}) == RC::ok);
    assert(rpc::successor(static_cast<unsigned>(RO::compact_transaction)) == RC::ok);
    assert(rpc::successor(static_cast<unsigned>(RO::generate)) == RC::successor);
    assert(rpc::timeout({true, 3900.}) == RC::ok && rpc::timeout({true, 3900.1}) == RC::timeout);
    namespace replay_view = pal::native_v1::model::replay_catalogue;
    replay_view::Row first{"a",
                           "one",
                           "shape",
                           std::string(64, 'a'),
                           "image",
                           "https://example.invalid/v1",
                           "api_key_ref",
                           "key",
                           "",
                           "family",
                           {},
                           {{"former", std::string(64, 'a')}, {"current", std::string(64, 'a')}}};
    replay_view::Row second{"b",
                            "two",
                            "shape",
                            std::string(64, 'b'),
                            "image",
                            "https://example.invalid/v1///",
                            "api_key_ref",
                            "key",
                            "",
                            "family"};
    replay_view::Row current{"current",
                             "three",
                             "shape",
                             std::string(64, 'c'),
                             "image",
                             "https://example.invalid/v1",
                             "api_key_ref",
                             "other",
                             "",
                             "family"};
    auto catalogue = replay_view::compile({true, {first, second, current}});
    assert(catalogue.code == replay_view::Code::ok && catalogue.selections.size() == 3);
    assert(catalogue.selections[0].bindings.size() == 3 &&
           catalogue.selections[0].bindings[1].endpoint == "b" &&
           catalogue.selections[0].bindings[2].endpoint == "former" &&
           catalogue.selections[0].aliases.size() == 1);
    assert(catalogue.selections[2].bindings.size() == 1);
    assert(replay_view::compile({true, {first, first}}).code == replay_view::Code::invalid);
}
