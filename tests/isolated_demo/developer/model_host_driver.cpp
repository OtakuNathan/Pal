#include "pal_native/model_host_port.hpp"
#include "cache_anchor_book.hpp"
#include <filesystem>
#include <cstdlib>
#include <iostream>
#include <iterator>
#include <source_location>
#include <thread>
#include <array>
#include <poll.h>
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
m::HostNumber opened(m::ModelHostPort& host, std::string request, std::string id) {
  auto result = host.generate({{"endpoint", std::move(request), 3000}, std::move(id), false});
  check(std::holds_alternative<m::HostOpened>(result));
  return std::get<m::HostOpened>(result).id;
}
ir::Json finish(m::ModelHostPort& host, m::HostNumber id) {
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
  if(argc == 4 && std::string_view(argv[1]) == "--typed-catalogue") {
    m::ModelHostPort host(4);
    check(bool(host.status()));
    // The exact same catalogue/shape service as the resident extension,
    // but all semantic and policy values here are authored in native C++.
    auto digest = std::string(64, 'a');
    m::HostEndpointFacts endpoint{"endpoint", digest, "fixture-origin"};
    endpoint.replay_policy = m::replay::Policy{{"openai_completion", "endpoint", "offline"},
                                               endpoint.replay_origin,
                                               {},
                                               {},
                                               {},
                                               false,
                                               {},
                                               m::replay::HistoryAdmission{false, false, false, false, false, false, false, false}};
    endpoint.replay_policy->accepted.insert(endpoint.replay_policy->target);
    endpoint.declared_levels = {"off"};
    endpoint.replay_policy->levels.insert("off");
    endpoint.generation_rules = m::HostGenerationRules{64, {}, std::vector<std::string>{"off"}, "off"};
    endpoint.budget_rules = m::HostBudgetRules{4096, 4096, 4096, 4096, false};
    endpoint.supports_vision = false;
    endpoint.recovery_rules = m::HostRecoveryRules{false, 0, 0, 0};
    auto catalog = host.configure_catalog({0, {std::move(endpoint)}});
    check(catalog.code == m::HostCatalogCode::ok && catalog.generation == 1);
    auto batch = ir::NativeValues::seal_messages({ir::Message{ir::Role::user, {ir::Text{"typed native user"}}, "u"}});
    check(std::holds_alternative<ir::MessageBatch>(batch));
    auto pin = std::get<ir::MessageBatch>(std::move(batch));
    auto slice = ir::MessageSlice::select(std::move(pin), 0, 1);
    check(std::holds_alternative<ir::MessageSlice>(slice));
    auto active = ir::NativeValues::seal_active_input({std::get<ir::MessageSlice>(std::move(slice))});
    check(std::holds_alternative<ir::ActiveInput>(active));
    m::budget::Input input{{"endpoint", "pal:resident"}, m::budget::BoundaryProfile{catalog.generation, digest}, "[]", {}, ""};
    input.active_input = std::get<ir::ActiveInput>(std::move(active));
    ir::Policy authored;
    authored.tool_choice = "none";
    input.surface = m::budget::Surface{std::move(authored), "offline", "pal:resident", "", ""};
    m::HostGenerationPolicyQuery query{
        "endpoint", digest, catalog.generation, {64, {}, {}, {}, ir::ThinkingSelection::lowest_supported, {m::policy::Configured::selected, {}}}, {},
        false,      ""};
    m::HostCataloguePreparation operation{query, {std::move(input), {0, 0, 0, 16, 0, 0, false, false, false, true}}, false, true, true, true};
    auto stale = operation;
    stale.policy.digest = std::string(64, 'b');
    stale.budget.request.boundary = m::budget::BoundaryProfile{catalog.generation, stale.policy.digest};
    auto refused = host.prepare_catalogue_request(std::move(stale));
    check(refused.admission.code == m::HostCatalogCode::stale && !refused.prepared);
    auto prepared = host.prepare_catalogue_request(std::move(operation));
    if(!prepared.prepared || !prepared.prepared->input) {
      std::cerr << "typed preparation: catalogue=" << static_cast<int>(prepared.admission.code)
                << " storage=" << static_cast<int>(prepared.admission.storage.code) << " policy=" << static_cast<int>(prepared.admission.result.decision.code);
      if(prepared.prepared)
        std::cerr << " budget=" << static_cast<int>(prepared.prepared->budget.count.plan.measured.code) << " "
                  << prepared.prepared->budget.count.plan.measured.diagnostic;
      if(prepared.failure) std::cerr << " failure=" << static_cast<int>(prepared.failure->kind) << " " << prepared.failure->diagnostic;
      std::cerr << "\n";
    }
    check(prepared.admission.code == m::HostCatalogCode::ok && prepared.admission.storage && prepared.admission.result.decision.code == m::policy::Code::ok &&
          prepared.prepared && prepared.prepared->input);
    check(prepared.prepared->budget.count.plan.measured && prepared.prepared->budget.count.plan.policy.count == m::budget::CountAction::local);
    auto prepared_value = std::move(*prepared.prepared->input);
    // An opening missing the measured native active pin is refused before
    // it can reach the provider; carry the exact owner-issued input.
    auto wrong = host.generate_retained({{prepared_value, {0, "[]", {}}, mount(argv[2], argv[3]), {}, 3000, false}, "wrong-input", false});
    auto* failure = std::get_if<m::Failure>(&wrong);
    check(failure && failure->extent == m::Extent::not_submitted);
    m::CountProjection projection{0, "[]", {}};
    projection.active_input = prepared_value.active_input;
    auto opening =
        host.generate_retained({{std::move(prepared_value), std::move(projection), mount(argv[2], argv[3]), {}, 3000, false}, "typed-response", false});
    check(std::holds_alternative<m::HostOpened>(opening));
    auto final = finish(host, std::get<m::HostOpened>(opening).id);
    check(final.at("finish_reason") == "stop" && final.at("message").at("message_id") == "typed-response");
    check(bool(host.shutdown()));
    std::cout << final.dump() << '\n';
    return 0;
  }
  if(argc == 2 && std::string_view(argv[1]) == "--anchor-book") {
    namespace a = m::anchor;
    auto batch = [](std::string id) {
      auto sealed = ir::NativeValues::seal_messages({ir::Message{ir::Role::user, {ir::Text{"fixture"}}, std::move(id)}});
      check(std::holds_alternative<ir::MessageBatch>(sealed));
      return std::get<ir::MessageBatch>(std::move(sealed));
    };
    auto left = ir::NativeValues::seal_left({"fixture", "cut", 1, 1}, batch("L"));
    check(std::holds_alternative<ir::FrozenLeftRef>(left));
    auto request =
        ir::NativeValues::seal_request({batch("R"), {}, ir::Policy{128}, "offline", "pal:resident", "", std::get<ir::FrozenLeftRef>(std::move(left))});
    check(std::holds_alternative<ir::RequestRef>(request));
    auto source = std::get<ir::RequestRef>(std::move(request));
    auto candidate = [&](std::string continuity, bool transient = false) {
      return a::Candidate{"endpoint", "turn", source, {transient, {{"continuity_id", std::move(continuity)}}}};
    };
    m::GenerationEvidence evidence;
    evidence.markers.emplace(m::CacheMarkerEvidence{m::CacheMarkerMode::explicit_tail, false, 52, "cache", 100, 100, false, {}});
    m::CacheMarkerPoint point{m::CacheMarkerLabel::anchor_fixed, m::CacheMarkerLane::output, 0, 0, 0, true, "L", "fingerprint", 100, "message"};
    evidence.markers->points.push_back(point);
    a::Book book;
    auto read = [&](bool confirmed = false, a::Tick at = 101) { return book.select({"pal:resident", "endpoint", confirmed}, at); };
    auto first = book.prepared(1, candidate("first"), evidence, 100);
    check(bool(first));
    auto selected = read();
    auto* material = std::get_if<a::Selection>(&selected);
    check(material && material->prefix->count == 1 && material->message_id == "L" && material->compact_scope_safe && !material->read_confirmed);
    book.observe(*first, {100, true}, 101); // own write cannot confirm
    check(std::holds_alternative<std::monostate>(read(true)));
    check(!book.prepared(2, candidate("side", true), evidence, 102));
    auto later = book.prepared(3, candidate("later"), evidence, 103);
    check(bool(later) && !book.prepared(2, candidate("stale"), evidence, 104));
    book.observe(*later, {100, false}, 105); // missing provider field is not a read
    check(std::holds_alternative<std::monostate>(read(true, 106)));
    later = book.prepared(4, candidate("later"), evidence, 107);
    book.observe(*later, {100, true}, 108);
    selected = read(true, 109);
    material = std::get_if<a::Selection>(&selected);
    check(material && material->read_confirmed && material->shell.find("first") != std::string::npos);
    book.renew(3, 1000000); // stale stream cannot renew
    check(std::holds_alternative<std::monostate>(read(false, 1800101)));
    later = book.prepared(5, candidate("new"), evidence, 1800102);
    check(bool(later));
    book.renew(5, 2000000);
    check(std::holds_alternative<a::Selection>(read(false, 3800000)));
    book.erase_endpoint("endpoint");
    check(std::holds_alternative<std::monostate>(read(false, 3800000)));
    return 0;
  }
  if(argc == 2 && std::string_view(argv[1]) == "--delay") {
    {
      m::ModelHostPort host(2);
      check(bool(host.status()));
      auto pending = host.begin_delay({40000});
      auto elapsed = host.begin_delay({1});
      check(bool(pending.status) && bool(elapsed.status) && pending.id.value != elapsed.id.value);
      check(host.take_delay(pending.id).status.code == m::PollCode::busy);
      check(host.begin_delay({1}).status.code == m::PollCode::overflow);
      check(!bool(host.shutdown()));
      auto take = [&](m::DelayOpened ticket, m::DelayOutcome expected) {
        pollfd fd{ticket.fd, POLLIN, 0};
        check(::poll(&fd, 1, 2000) == 1);
        auto joined = host.take_delay(ticket.id);
        check(bool(joined.status) && joined.outcome == expected && !joined.system);
        check(host.take_delay(ticket.id).status.code == m::PollCode::missing);
      };
      take(elapsed, m::DelayOutcome::elapsed);
      check(bool(host.cancel_delay(pending.id)));
      take(pending, m::DelayOutcome::cancelled);
      check(bool(host.shutdown()));
    }
    {
      m::ModelHostPort host(2);
      check(bool(host.begin_delay({40000}).status)); // destructor joins abandoned timer
    }
    return 0;
  }

  if(argc == 4 && std::string_view(argv[1]) == "--cache-profile") {
    m::ModelHostPort host(4);
    check(bool(host.status()));
    m::CacheLifetimeQuery query{"openai", "gpt-6.2-sol", "openai_response", "https://api.openai.com/v1", "api_key_ref", "http", {"30m"}, {}, false};
    auto original = host.cache_lifetime({argv[2], query});
    auto replacement = host.cache_lifetime({argv[3], query});
    check(bool(original) && original.value.ttl == 1800 && original.value.paid && original.value.paid->read == .05);
    check(bool(replacement) && replacement.value.ttl == 77 && replacement.value.paid && replacement.value.paid->read == .125);
    m::BindingPolicyQuery binding{"openai", "gpt-6.2-sol", "openai_response", "https://api.openai.com/v1", {{"prompt_cache", {{"mode", "explicit"}}}},
                                  1024,     1024};
    auto original_policy = host.binding_policy({argv[2], binding});
    auto replacement_policy = host.binding_policy({argv[3], std::move(binding)});
    check(bool(original_policy) && original_policy.value.valid && original_policy.value.mode == "explicit" && original_policy.value.marker &&
          original_policy.value.marker->limit == 52 && original_policy.value.route.compact == "openai_responses" &&
          original_policy.value.route.standard_input == 272000);
    check(bool(replacement_policy) && replacement_policy.value.valid && replacement_policy.value.mode == "disabled" && !replacement_policy.value.marker &&
          replacement_policy.value.route.physical_window == 777000 && replacement_policy.value.route.standard_input == 1000);
    check(bool(host.shutdown()));
    return 0;
  }
  if(argc == 5 && std::string_view(argv[1]) == "--retry") {
    std::string request(std::istreambuf_iterator<char>(std::cin), {});
    std::string mode = argv[4];
    m::ModelHostPort host(4);
    check(bool(host.status()));
    check(bool(host.mount(mount(argv[2], std::string(argv[3]) + "/original/v1")).status));
    m::HostGenerate input{{"endpoint", std::move(request), 3000}, "retry", false};
    input.poll = true;
    input.retry = {3, 0};
    auto result = host.generate(std::move(input));
    check(std::holds_alternative<m::HostOpened>(result));
    auto opened = std::move(std::get<m::HostOpened>(result));
    check(opened.poll_fd >= 0);
    auto take = [&](m::PollAdmission admitted) {
      check(bool(admitted.status));
      pollfd fd{opened.poll_fd, POLLIN, 0};
      check(::poll(&fd, 1, 5000) == 1);
      auto joined = host.take_observed_poll({opened.id, admitted.ticket});
      check(bool(joined.status) && bool(joined.value));
      return std::move(*joined.value);
    };
    unsigned rejected = 0, retried = 0;
    bool complete = false, cancelled = false, failed = false;
    for(unsigned i = 0; i < 100; ++i) {
      auto admitted = host.begin_presentation_poll(opened.id);
      if(mode == "cancel" && rejected) check(std::holds_alternative<m::CancelSignalled>(host.cancel(opened.id)));
      auto value = take(admitted);
      if(auto* notice = std::get_if<std::unique_ptr<m::AttemptNotice>>(&value)) {
        if(auto* failure = std::get_if<m::AttemptRejected>(notice->get())) {
          ++rejected;
          check(failure->failure.http_status == 429 && failure->response_id == "retry" && failure->index == 0 && failure->delay_ms == 500);
          // Replacement publishes a different URL, but the logical attempt
          // retains its original immutable service generation and IR.
          check(bool(host.mount(mount(argv[2], std::string(argv[3]) + "/wrong/v1")).status));
        } else {
          auto& retry = std::get<m::AttemptOpened>(**notice);
          ++retried;
          check(retry.index == 1 && retry.response_id == "retry-retry-1" && retry.wire_bytes > 0);
        }
        continue;
      }
      auto raw = std::move(value).raw().value;
      if(auto* terminal = std::get_if<m::Completed>(&raw)) {
        complete = true;
        check(terminal->response->message.message_id == "retry-retry-1");
        break;
      }
      if(std::holds_alternative<m::Cancelled>(raw)) {
        cancelled = true;
        break;
      }
      if(auto* failure = std::get_if<m::Failure>(&raw)) {
        std::cerr << "terminal failure=" << failure->diagnostic << " extent=" << static_cast<int>(failure->extent) << "\n";
        failed = true;
        break;
      }
    }
    if(mode == "cancel") check(rejected == 1 && !retried && cancelled && !complete && !failed);
    else if(mode == "accepted-failure") check(!rejected && !retried && failed && !complete && !cancelled);
    else check(rejected == 1 && retried == 1 && complete && !cancelled && !failed);
    check(bool(host.close_poll(opened.id)));
    check(std::holds_alternative<m::Joined>(host.close(opened.id)));
    check(bool(host.shutdown()));
    return 0;
  }
  if(argc == 4 && std::string_view(argv[1]) == "--marker-carrier") {
    std::string request(std::istreambuf_iterator<char>(std::cin), {});
    m::ModelHostPort host(4);
    check(bool(host.status()));
    auto config = mount(argv[2], argv[3]);
    config.shape = "openai_response";
    config.model_id = "offline";
    config.options =
        R"({"cache_affinity":{"kind":"key","profile":""},"cache_marker_policy":{"mode":"explicit","gateway":false,"lookup_limit":4},"response_keepalive":true})";
    check(bool(host.mount(std::move(config)).status));
    m::HostGenerate input{{"endpoint", std::move(request), 3000}, "first", false};
    input.cache_scope = m::HostCacheScope{"turn", "turn", true, {}};
    auto opening = host.generate(std::move(input));
    check(std::holds_alternative<m::HostOpened>(opening));
    auto id = std::get<m::HostOpened>(opening).id;
    bool terminal = false;
    for(unsigned i = 0; i < 100; ++i) {
      auto value = host.next(id).value;
      if(std::holds_alternative<m::Completed>(value)) {
        terminal = true;
        break;
      }
      check(std::holds_alternative<m::Activity>(value));
    }
    check(terminal);
    auto accepted = host.accept_stream(id);
    check(std::holds_alternative<m::Joined>(accepted));
    auto token = std::get<m::Joined>(accepted).keepalive_token;
    check(token);
    auto prepared = host.prepare_keepalive({{token}, "endpoint", 3000, false});
    check(std::holds_alternative<m::HostOpened>(prepared));
    auto heartbeat = std::get<m::HostOpened>(prepared).id;
    bool complete = false;
    for(unsigned i = 0; i < 100; ++i) {
      auto value = host.next(heartbeat).value;
      if(auto* done = std::get_if<m::KeepaliveCompleted>(&value)) {
        check(done->evidence.usage && done->evidence.usage->cached_input_tokens == 40000);
        complete = true;
        break;
      }
      check(std::holds_alternative<m::Activity>(value));
    }
    check(complete && std::holds_alternative<m::Joined>(host.close(heartbeat)));
    check(std::holds_alternative<m::Joined>(host.drop_keepalive({{token}})));
    check(std::holds_alternative<m::Failure>(host.prepare_keepalive({{token}, "endpoint", 3000, false})));
    check(bool(host.shutdown()));
    return 0;
  }
  if(argc == 4 && std::string_view(argv[1]) == "--initial-budget") {
    std::string request(std::istreambuf_iterator<char>(std::cin), {});
    m::ModelHostPort host(4);
    check(bool(host.status()));
    auto config = mount(argv[2], argv[3]);
    config.shape = "openai_response";
    config.options = R"({"count_input":true})";
    check(bool(host.mount(std::move(config)).status));
    for(bool required : {false, true}) {
      m::budget::CountTerms terms{1000, 100, 0, 20, 10, 5, false, required};
      auto opening = host.prepare_budget_count({{{"endpoint", request, 3000}, m::AuxKind::count}, terms});
      check(std::holds_alternative<m::HostOpened>(opening));
      auto id = std::get<m::HostOpened>(opening).id;
      bool terminal = false;
      for(unsigned i = 0; i < 100; ++i) {
        auto value = host.next_observed(id);
        if(required) {
          auto* raw = std::get_if<m::HostObservation>(&value);
          check(raw != nullptr);
          if(auto* failed = std::get_if<m::Failure>(&raw->value)) {
            check(failed->http_status == 503 && failed->extent == m::Extent::submitted);
            terminal = true;
            break;
          }
        } else if(auto* settled = std::get_if<m::budget::CountSettlement>(&value)) {
          check(settled->input_tokens == 45 && settled->target == 100 && !settled->premium && !settled->estimate_high && settled->count_failure &&
                settled->count_failure->http_status == 503);
          auto raw = std::move(value).raw();
          check(std::holds_alternative<m::Failure>(raw.value)); // raw count must not invent provider evidence.
          terminal = true;
          break;
        }
        auto* raw = std::get_if<m::HostObservation>(&value);
        check(raw && std::holds_alternative<m::Activity>(raw->value));
      }
      check(terminal && std::holds_alternative<m::Joined>(host.close(id)));
    }
    constexpr auto largest = std::numeric_limits<m::budget::Tokens>::max();
    auto wide = m::settle_budget_count({{largest, 1, 0, largest, largest, largest, false, false}, {}});
    check(wide.code == m::budget::Code::ok && wide.estimate_high == 4 && wide.estimate == largest - 4);
    check(bool(host.shutdown()));
    return 0;
  }
  if(argc == 4 && std::string_view(argv[1]) == "--recovery") {
    std::string request(std::istreambuf_iterator<char>(std::cin), {});
    m::ModelHostPort host(4);
    check(bool(host.status()));
    check(bool(host.mount(mount(argv[2], std::string(argv[3]) + "/original/v1")).status));
    m::HostGenerate input{{"endpoint", request, 3000}, "first", false};
    input.recovery.capture = true;
    auto opening = host.generate(std::move(input));
    check(std::holds_alternative<m::HostOpened>(opening));
    auto initial = std::get<m::HostOpened>(opening).id;
    auto terminal = [&](m::HostNumber id) {
      for(unsigned i = 0; i < 1000; ++i) {
        auto value = host.next(id);
        if(std::holds_alternative<m::Completed>(value.value)) return value;
        check(std::holds_alternative<m::Activity>(value.value));
      }
      std::abort();
    };
    auto first = terminal(initial);
    auto root = std::get<m::Completed>(first.value).response;
    auto binding = std::move(first.recovery);
    check(binding && root->finish_reason == ir::Finish::length);
    auto sanitize = [&] { return host.recover_transform({"endpoint", {m::RecoveryOperation::sanitize, {{root, {"first"}}}, {}}, binding}); };
    check(std::holds_alternative<m::Failure>(std::get<m::HostObservation>(sanitize()).value));
    check(std::holds_alternative<m::Joined>(host.close(initial)));
    check(bool(host.mount(mount(argv[2], std::string(argv[3]) + "/replacement/v1")).status));
    auto safe = sanitize();
    check(std::holds_alternative<m::HostObservation>(safe));
    auto sanitized = std::get<m::Completed>(std::get<m::HostObservation>(safe).value).response;
    auto parsed = ir::parse_json(request);
    check(std::holds_alternative<ir::Json>(parsed));
    auto candidate = std::move(std::get<ir::Json>(parsed));
    candidate["policy"]["max_output_tokens"] = 256;
    m::HostRecoveryGenerate continuation{m::RecoveryPermit{binding, 3, 1, 256, sanitized}, "second", 3000, false, false};
    auto next_open = host.generate_recovery(std::move(continuation));
    check(std::holds_alternative<m::HostOpened>(next_open));
    auto next = std::get<m::HostOpened>(next_open).id;
    auto second = terminal(next);
    auto final = std::get<m::Completed>(second.value).response;
    check(final->finish_reason == ir::Finish::stop);
    auto merge = [&] {
      return host.recover_transform({"endpoint", {m::RecoveryOperation::merge, {{sanitized, {"first"}}, {final, {"second"}}}, {}}, binding});
    };
    check(std::holds_alternative<m::Failure>(std::get<m::HostObservation>(merge()).value));
    check(std::holds_alternative<m::Joined>(host.close(next)));
    auto combined = merge();
    check(std::holds_alternative<m::HostObservation>(combined));
    auto merged = std::get<m::Completed>(std::get<m::HostObservation>(combined).value).response;
    check(merged->provider_response_count == 2 && merged->attempt_ids.size() == 2);
    binding.reset();
    auto replacement = opened(host, candidate.dump(), "replacement");
    check(finish(host, replacement).at("finish_reason") == "stop");
    check(bool(host.shutdown()));
    return 0;
  }
  if(argc == 7 && std::string_view(argv[1]) == "--api-key") {
    std::string request(std::istreambuf_iterator<char>(std::cin), {});
    m::ModelHostPort host(8);
    check(bool(host.status()));
    check(std::holds_alternative<m::Joined>(host.configure_secrets({argv[4], argv[5], argv[6]})));
    auto config = mount(argv[2], argv[3]);
    config.headers.clear();
    config.options =
        R"({"api_key_access":{"environment":"PAL_SYNTHETIC_HOST_KEY","service":"fixture","account":"api-key","header":"Authorization","prefix":"Bearer "}})";
    check(bool(host.mount(std::move(config)).status));
    std::array<m::HostNumber, 2> ids{};
    std::thread first([&] { ids[0] = opened(host, request, "one"); });
    std::thread second([&] { ids[1] = opened(host, request, "two"); });
    first.join();
    second.join();
    check(ids[0].value != ids[1].value);
    (void)finish(host, ids[0]);
    (void)finish(host, ids[1]);
    check(bool(host.shutdown()));
    return 0;
  }
  check(argc == 4);
  std::string request(std::istreambuf_iterator<char>(std::cin), {});
  ir::Json result = ir::Json::array();
  {
    m::ModelHostPort host(8);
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
    m::ModelHostPort host(4);
    check(bool(host.status()) && bool(host.mount(mount(argv[1], std::string(argv[3]) + "/abandoned/v1")).status));
    (void)opened(host, request, "abandoned");
  }
  std::cout << result.dump();
}
