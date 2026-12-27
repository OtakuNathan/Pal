#include "pal_native/model_host_port.hpp"
#include "cache_anchor_book.hpp"
#include "strategy/paid_terms.hpp"
#include "compact_unicode_decimal.hpp"
#include <filesystem>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <iterator>
#include <source_location>
#include <thread>
#include <array>
#include <poll.h>
#include <uv.h>
namespace m = pal::native_v1::model;
namespace ir = pal::native_v1::ir;
void check(bool ok, std::source_location loc = std::source_location::current()) {
    if (!ok) {
        std::cerr << "native model host failed at " << loc.line() << "\n";
        std::abort();
    }
}
// Test the native receipt contract on an actual libuv consumer lane.
// Neither preparation nor a stream pull blocks this loop on BlockingReplies.
class NativeConsumer {
    m::ModelHostPort& host_;
    uv_loop_t loop_{};
    struct Pending {
        m::ModelHostPort* host;
        m::ModelAsyncTicket ticket;
        std::optional<m::ModelAsyncResult> value;
    };

  public:
    explicit NativeConsumer(m::ModelHostPort& host) : host_(host) {
        check(uv_loop_init(&loop_) == 0);
    }
    ~NativeConsumer() {
        check(uv_loop_close(&loop_) == 0);
    }
    m::ModelAsyncResult receive(m::ModelAsyncOpened opened) {
        check(bool(opened.status) && opened.fd >= 0);
        uv_poll_t watcher{};
        Pending pending{&host_, opened.ticket, {}};
        check(uv_poll_init(&loop_, &watcher, opened.fd) == 0);
        watcher.data = &pending;
        check(uv_poll_start(&watcher, UV_READABLE, [](uv_poll_t* handle, int status, int) {
                  check(status == 0);
                  auto* state = static_cast<Pending*>(handle->data);
                  auto result = state->host->take_native_async(state->ticket);
                  check(bool(result.status));
                  if (!result.value)
                      return;
                  state->value.emplace(std::move(*result.value));
                  check(uv_poll_stop(handle) == 0);
                  uv_close(reinterpret_cast<uv_handle_t*>(handle), nullptr);
              }) == 0);
        (void)uv_run(&loop_, UV_RUN_DEFAULT);
        check(pending.value.has_value());
        check(host_.take_native_async(opened.ticket).status.code == m::PollCode::stale);
        return std::move(*pending.value);
    }
    template <class Result, class Arg> Result call(Arg input) {
        auto receipt = receive(host_.begin_native_async(m::ModelAsyncInput(std::move(input))));
        check(std::holds_alternative<Result>(receipt));
        return std::get<Result>(std::move(receipt));
    }
};
m::MountInput mount(std::string image, std::string url) {
    auto assembly =
        (std::filesystem::path(image).parent_path() / "pal_model_default_assembly.so").string();
    auto strategy =
        (std::filesystem::path(image).parent_path() / "pal_model_common_strategies.so").string();
    return {std::move(image),
            "endpoint",
            "offline",
            std::move(url),
            "openai_completion",
            "scope",
            "{}",
            "",
            {{"X-Arbitrary", "one"}},
            true,
            std::move(assembly),
            std::move(strategy)};
}
m::HostNumber opened(m::ModelHostPort& host, std::string request, std::string id) {
    auto result = host.generate({{"endpoint", std::move(request), 3000}, std::move(id), false});
    check(std::holds_alternative<m::HostOpened>(result));
    return std::get<m::HostOpened>(result).id;
}
ir::Json finish(m::ModelHostPort& host, m::HostNumber id) {
    for (unsigned i = 0; i < 1000; ++i) {
        auto value = host.next(id).value;
        if (auto* complete = std::get_if<m::Completed>(&value)) {
            auto encoded = ir::encode_response(&*complete->response.get());
            check(std::holds_alternative<ir::Json>(encoded));
            check(std::holds_alternative<m::Joined>(host.close(id)));
            return std::move(std::get<ir::Json>(encoded));
        }
        check(std::holds_alternative<m::Activity>(value));
    }
    std::abort();
}
int bound_opaque(std::string image, std::string url, std::string expectation, std::string db) {
    m::ModelHostPort host(4);
    check(bool(host.status()));
    NativeConsumer consumer(host);
    auto digest = std::string(64, 'a');
    auto origin = std::string(64, 'b');
    m::HostEndpointFacts endpoint{"endpoint", digest, origin};
    endpoint.replay_policy = m::replay::Policy{
        {"openai_response", "endpoint", "offline"},
        endpoint.replay_origin,
        {},
        {},
        {"low"},
        false,
        {},
        m::replay::HistoryAdmission{false, false, false, false, false, false, false, false}};
    endpoint.replay_policy->accepted.insert(endpoint.replay_policy->target);
    endpoint.declared_levels = {"low"};
    endpoint.generation_rules =
        m::HostGenerationRules{64, {}, std::vector<std::string>{"low"}, "low"};
    endpoint.budget_rules = m::HostBudgetRules{4096, 4096, 4096, 4096, true};
    endpoint.supports_vision = false;
    endpoint.recovery_rules = m::HostRecoveryRules{false, 0, 0, 0};
    endpoint.compact_route = m::HostCompactRoute{m::HostCompactMode::opaque_window, 2048};
    auto source = mount(std::move(image), std::move(url));
    source.shape = "openai_response";
    source.options = ir::Json{
        {"compact", true},
        {"count_input", true},
        {"native_origin", origin},
        {"thinking_levels",
         {"low"}}}.dump();
    endpoint.access = m::HostAccessSelection{source.assembly_image,
                                             {source.endpoint_id, source.model_id, source.base_url,
                                              source.shape, "local_provider_auth", "http", "", ""}};
    endpoint.mount.emplace(std::move(source));
    auto catalogue = host.configure_catalog({0, {endpoint}, true});
    check(catalogue.code == m::HostCatalogCode::ok && catalogue.generation == 1);
    check(bool(host.apply_settings(m::settings::Configure{std::move(db)})));
    auto selected = host.capture_catalogue_settings({1, false, "fixture-time"});
    check(selected.code == m::HostCatalogCode::ok && selected.setting.view &&
          selected.setting.view->active == "endpoint");
    auto route = host.read_catalogue_binding({1, {}, false});
    check(route.code == m::HostCatalogCode::ok && route.binding && route.compact_route &&
          route.compact_route->mode == m::HostCompactMode::opaque_window);
    ir::Message fixed{ir::Role::system, {ir::Text{"fixed native preamble"}}, "s"};
    fixed.prompt_region = ir::Region::stable_system;
    ir::Message user{ir::Role::user, {ir::Text{"ordinary fixture question"}}, "u"};
    user.prompt_region = ir::Region::settled_history;
    ir::Message answer{ir::Role::assistant, {ir::Text{"ordinary fixture answer"}}, "a"};
    answer.prompt_region = ir::Region::settled_history;
    auto batch = std::get<ir::MessageBatch>(
        ir::NativeValues::seal_messages({std::move(fixed), std::move(user), std::move(answer)}));
    auto slice = std::get<ir::MessageSlice>(ir::MessageSlice::select(std::move(batch), 0, 3));
    auto prefix = std::get<ir::FrozenInput>(ir::NativeValues::seal_input({std::move(slice)}));
    m::budget::Input input{
        {"endpoint", "compact:fixture"}, m::budget::BoundaryProfile{1, digest}, "[]", {}, ""};
    input.frozen_input = prefix;
    ir::Policy surface;
    surface.tool_choice = "none";
    input.surface = m::budget::Surface{std::move(surface), {}, "compact:fixture", "", ""};
    m::HostGenerationPolicyQuery policy{"endpoint",
                                        digest,
                                        1,
                                        {64,
                                         {},
                                         {},
                                         {},
                                         ir::ThinkingSelection::lowest_supported,
                                         {m::policy::Configured::selected, {}}},
                                        {},
                                        false,
                                        ""};
    m::HostCataloguePreparation request{
        policy, {std::move(input), {0, 0, 0, 16, 0, 0, false, false, true, true}},
        false,  true,
        true,   true};
    request.require_active_route = true;
    request.opaque_checkpoint = true;
    ir::Message successor_fixed{
        ir::Role::system,
        {ir::Text{expectation == "changed" ? "new native preamble" : "fixed native preamble"}},
        "next"};
    successor_fixed.prompt_region = ir::Region::stable_system;
    auto next_batch =
        std::get<ir::MessageBatch>(ir::NativeValues::seal_messages({std::move(successor_fixed)}));
    auto next_slice = std::get<ir::MessageSlice>(ir::MessageSlice::select(next_batch, 0, 1));
    auto next_fixed =
        std::get<ir::FrozenInput>(ir::NativeValues::seal_input({std::move(next_slice)}));
    request.opaque_successor = next_fixed;
    auto wrong = request;
    wrong.opaque_successor = {};
    check(consumer.call<m::HostCataloguePrepared>(std::move(wrong)).admission.code ==
          m::HostCatalogCode::invalid);
    wrong = request;
    wrong.opaque_successor = prefix; // real source contains dialogue, not fixed instructions
    check(consumer.call<m::HostCataloguePrepared>(std::move(wrong)).admission.code ==
          m::HostCatalogCode::invalid);
    wrong = request;
    wrong.semantic_checkpoint = true;
    check(consumer.call<m::HostCataloguePrepared>(std::move(wrong)).admission.code ==
          m::HostCatalogCode::invalid);
    wrong = request;
    wrong.budget.request.surface->policy.tool_choice = "auto";
    check(consumer.call<m::HostCataloguePrepared>(std::move(wrong)).admission.code ==
          m::HostCatalogCode::invalid);
    wrong = request;
    wrong.budget.request.surface->suffix = "[]";
    check(consumer.call<m::HostCataloguePrepared>(std::move(wrong)).admission.code ==
          m::HostCatalogCode::invalid);
    wrong = request;
    auto forbidden = std::get<ir::MessageBatch>(ir::NativeValues::seal_messages(
        {ir::Message{ir::Role::tool, {ir::Text{"inert fixture tool text"}}, "t"}}));
    auto forbidden_slice =
        std::get<ir::MessageSlice>(ir::MessageSlice::select(std::move(forbidden), 0, 1));
    wrong.budget.request.frozen_input =
        std::get<ir::FrozenInput>(ir::NativeValues::seal_input({std::move(forbidden_slice)}));
    check(consumer.call<m::HostCataloguePrepared>(std::move(wrong)).admission.code ==
          m::HostCatalogCode::invalid);
    auto prepared = consumer.call<m::HostCataloguePrepared>(std::move(request));
    if (!prepared.prepared || !prepared.prepared->input) {
        std::cerr << "opaque preparation " << static_cast<int>(prepared.admission.code) << '\n';
        if (prepared.prepared)
            std::cerr << prepared.prepared->budget.count.plan.measured.diagnostic << '\n';
        if (prepared.failure)
            std::cerr << prepared.failure->diagnostic << '\n';
    }
    check(prepared.admission.code == m::HostCatalogCode::ok && prepared.prepared &&
          prepared.prepared->input && prepared.attempt.value);
    auto id = prepared.attempt;
    auto seed = std::move(*prepared.prepared->input);
    auto legacy_begin = host.begin_compact({seed, false, false});
    check(std::holds_alternative<m::Failure>(legacy_begin) &&
          std::get<m::Failure>(legacy_begin).extent == m::Extent::not_submitted);
    auto legacy_control = host.control_compact({id, m::compact::ControlAction::described, true});
    check(legacy_control.action == m::compact::Action::refused &&
          legacy_control.diagnostic == "compact program owns effect");
    check(seed.opaque_prefix == prefix && seed.opaque_successor == next_fixed &&
          !seed.semantic_prefix);
    m::CountProjection projection{0, "", {}};
    projection.detached = prefix;
    m::BoundGenerateOpening opening{seed, projection, 3000, false};
    auto substituted = opening;
    substituted.projection.detached = {};
    auto denied =
        consumer.call<m::CompactProgramResult>(m::BoundOpaqueAdvance{id, std::move(substituted)});
    check(std::holds_alternative<m::Failure>(denied) &&
          std::get<m::Failure>(denied).extent == m::Extent::not_submitted);
    // Even substituting both public seed and layout pins is refused:
    // the real attempt retains its original measured L identity.
    auto alien_batch = std::get<ir::MessageBatch>(ir::NativeValues::seal_messages(
        {ir::Message{ir::Role::user, {ir::Text{"alien"}}, "alien"}}));
    auto alien_slice =
        std::get<ir::MessageSlice>(ir::MessageSlice::select(std::move(alien_batch), 0, 1));
    auto alien = std::get<ir::FrozenInput>(ir::NativeValues::seal_input({std::move(alien_slice)}));
    auto forged = opening;
    forged.seed.opaque_prefix = alien;
    forged.projection.detached = std::move(alien);
    auto proof =
        consumer.call<m::CompactProgramResult>(m::BoundOpaqueAdvance{id, std::move(forged)});
    check(std::holds_alternative<m::Failure>(proof) &&
          std::get<m::Failure>(proof).extent == m::Extent::not_submitted);
    auto copy_slice =
        std::get<ir::MessageSlice>(ir::MessageSlice::select(std::move(next_batch), 0, 1));
    auto other_fixed =
        std::get<ir::FrozenInput>(ir::NativeValues::seal_input({std::move(copy_slice)}));
    check(other_fixed != next_fixed);
    auto swapped = opening;
    swapped.seed.opaque_successor = std::move(other_fixed);
    auto refused_successor =
        consumer.call<m::CompactProgramResult>(m::BoundOpaqueAdvance{id, std::move(swapped)});
    check(std::holds_alternative<m::Failure>(refused_successor) &&
          std::get<m::Failure>(refused_successor).extent == m::Extent::not_submitted);
    auto ordinary = consumer.call<m::HostGenerateResult>(
        m::BoundRetainedGenerate{opening, "not-generation", false});
    check(std::holds_alternative<m::Failure>(ordinary) &&
          std::get<m::Failure>(ordinary).extent == m::Extent::not_submitted);
    auto result =
        consumer.call<m::CompactProgramResult>(m::BoundOpaqueAdvance{id, std::move(opening)});
    unsigned count = 0, submissions = 0, joined = 0;
    bool possibly_submitted = false, failed = false;
    for (unsigned step = 0; step < 100; ++step) {
        if (auto* carrier = std::get_if<m::HostOpened>(&result)) {
            auto stream = carrier->id;
            auto early = consumer.call<m::CompactProgramResult>(m::BoundOpaqueAdvance{id});
            check(std::holds_alternative<m::Failure>(early));
            bool terminal = false;
            for (unsigned i = 0; i < 1000; ++i) {
                auto observed = consumer.call<m::Observed>(m::AsyncObserve{stream});
                if (auto* receipt = std::get_if<m::compact::CountReceipt>(&observed)) {
                    ++count;
                    failed = receipt->step.action == m::compact::Action::refused;
                    terminal = true;
                    break;
                }
                if (auto* proposal = std::get_if<m::OwnedCompactProposal>(&observed)) {
                    check(proposal->output.value && proposal->marker.value);
                    terminal = true;
                    break;
                }
                auto* observation = std::get_if<m::HostObservation>(&observed);
                check(observation);
                if (auto* failure = std::get_if<m::Failure>(&observation->value)) {
                    std::cerr << "opaque receipt failure: " << failure->diagnostic << '\n';
                    failed = true;
                    terminal = true;
                    break;
                }
                check(std::holds_alternative<m::Activity>(observation->value));
            }
            check(terminal && std::holds_alternative<m::Joined>(
                                  consumer.call<m::CloseResult>(m::AsyncClose{stream})));
            ++joined;
            if (failed)
                break;
            result = consumer.call<m::CompactProgramResult>(m::BoundOpaqueAdvance{id});
            continue;
        }
        if (std::holds_alternative<m::CompactSubmitReady>(result)) {
            check(!possibly_submitted);
            possibly_submitted = true;
            ++submissions;
            result = consumer.call<m::CompactProgramResult>(m::BoundOpaqueAdvance{id, {}, true});
            continue;
        }
        if (auto* complete = std::get_if<m::compact::CatalogueResult>(&result)) {
            check((expectation == "success" || expectation == "changed") && joined == 3 &&
                  count == 2 && submissions == 1 && complete->tokens == 41 &&
                  complete->endpoint == "endpoint" && complete->model == "offline" &&
                  complete->output.value && complete->marker.value);
            auto const& marker = *complete->marker.value;
            check(marker.fields["adapter"] == "native-assembly.v1:" + digest &&
                  marker.fields["origin"] == origin &&
                  marker.fields["input_token_upper_bound"] == 41 && marker.prefix);
            std::cout << ir::Json{{"output", *complete->output.value},
                                  {"marker", marker.fields},
                                  {"prefix", *marker.prefix}}
                             .dump();
            check(bool(host.shutdown()));
            return 0;
        }
        if (auto* failure = std::get_if<m::Failure>(&result))
            std::cerr << "opaque program: " << failure->diagnostic << '\n';
        if (auto* failure = std::get_if<m::compact::Step>(&result))
            std::cerr << "opaque step: " << failure->diagnostic << '\n';
        failed = true;
        break;
    }
    check(failed && expectation != "success" && expectation != "changed");
    auto disposition =
        consumer.call<m::compact::FailureDisposition>(m::compact::Finish{id, possibly_submitted});
    check(disposition != m::compact::FailureDisposition::invalid);
    if (expectation == "source")
        check(!possibly_submitted && count == 1 && joined == 1);
    else if (expectation == "successor")
        check(possibly_submitted && count == 2 && joined == 3);
    else if (expectation == "submit" || expectation == "output")
        check(possibly_submitted && count == 1 && joined == 2);
    std::cout
        << ir::Json{{"failed", true}, {"joined", joined}, {"submissions", submissions}}.dump();
    check(bool(host.shutdown()));
    return 0;
}

int human_reminder_generation(std::string image, std::string url, std::string db, bool paid = false,
                              bool anthropic = false, std::string heartbeat_mode = {}) {
    m::ModelHostPort host(4);
    check(bool(host.status()));
    NativeConsumer consumer(host);
    auto digest = std::string(64, 'a');
    auto origin = std::string(64, 'b');
    m::HostEndpointFacts endpoint{"endpoint", digest, origin};
    endpoint.replay_policy = m::replay::Policy{
        {anthropic ? "anthropic_messages"
         : paid    ? "openai_response"
                   : "openai_completion",
         "endpoint", "offline"},
        origin,
        {},
        {},
        {"low"},
        false,
        {},
        m::replay::HistoryAdmission{false, false, false, false, false, false, false, false}};
    endpoint.replay_policy->accepted.insert(endpoint.replay_policy->target);
    endpoint.declared_levels = {"low"};
    endpoint.generation_rules =
        m::HostGenerationRules{64, {}, std::vector<std::string>{"low"}, "low"};
    endpoint.budget_rules = m::HostBudgetRules{4096, 4096, 4096, 4096, false};
    endpoint.supports_vision = false;
    endpoint.recovery_rules = m::HostRecoveryRules{false, 0, 0, 0};
    endpoint.compact_route = m::HostCompactRoute{m::HostCompactMode::semantic_checkpoint, 2048};
    auto source = mount(std::move(image), url);
    const bool scoped = paid || anthropic;
    if (scoped) {
        source.shape = anthropic ? "anthropic_messages" : "openai_response";
        source.assembly_image = (std::filesystem::path(source.image).parent_path() /
                                 "pal_model_fixture_cache_assembly.so")
                                    .string();
        source.options =
            anthropic
                ? R"({"instructions":true,"anthropic_cache_policy":{"gateway":false,"minimum":1,"threshold":0,"read":0.1,"anchor_write":2.0,"frontier_write":1.25},"anthropic_cache_binding":"fixture","anthropic_keepalive":true})"
                : R"({"cache_affinity":{"kind":"key","profile":""},"cache_marker_policy":{"mode":"explicit","gateway":false,"lookup_limit":4},"response_keepalive":true})";
        if (anthropic && !paid) {
            auto options = std::get<ir::Json>(ir::parse_json(source.options));
            options["anthropic_keepalive"] = false;
            source.options = options.dump();
        }
    }
    const auto assembly_path = std::filesystem::path(source.assembly_image);
    const auto retired_path = assembly_path.string() + ".private-fixture";
    endpoint.cache_declaration = m::HostCacheDeclaration{
        anthropic ? "anthropic" : "openai",
        url,
        {{"reminder_ttl_seconds", heartbeat_mode.empty()               ? 600
                                  : heartbeat_mode.starts_with("hot_") ? 11
                                                                       : 10}},
        m::HostCacheReminderDeclaration{scoped ? "explicit" : "implicit", std::string(64, 'c'),
                                        paid, scoped}};
    endpoint.access = m::HostAccessSelection{source.assembly_image,
                                             {source.endpoint_id, source.model_id, source.base_url,
                                              source.shape, "local_provider_auth", "http", "", ""}};
    endpoint.mount.emplace(std::move(source));
    auto catalogue = host.configure_catalog({0, {endpoint}, true});
    check(catalogue.code == m::HostCatalogCode::ok && catalogue.generation == 1);
    check(bool(host.apply_settings(m::settings::Configure{std::move(db)})));
    auto selected = host.capture_catalogue_settings({1, false, "fixture-time"});
    check(selected.code == m::HostCatalogCode::ok && selected.setting.view &&
          selected.setting.view->active == "endpoint");
    auto usage =
        host.apply_usage(m::usage::Configure{"joined_human_model_submissions", "fixture-time"});
    check(usage.code == m::usage::Code::ok);
    auto now = [] {
        return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch())
            .count();
    };
    check(!host.read_catalogue_reminder({1, now()}).observation.present);
    auto configure_deadline = [&](m::cache_configuration::Command request) {
        return std::get<m::HostCacheConfigurationObservation>(
            consumer.call<m::ModelControlResult>(m::ModelControlInput(std::move(request))));
    };
    auto initial = configure_deadline({});
    check(initial.deadline && std::get<m::reminder::DeadlineRefusal>(*initial.deadline) ==
                                  m::reminder::DeadlineRefusal::absent);

    std::uint64_t last_token = 0;
    auto run = [&](std::string id, m::HumanGenerateKind kind, bool success, bool retired = false,
                   std::string cache_turn = {}) {
        if (scoped && kind == m::HumanGenerateKind::ordinary && cache_turn.empty())
            cache_turn = id + ":turn";
        auto scope = kind == m::HumanGenerateKind::ordinary ? std::string("pal:resident")
                                                            : std::string("pal:side:fixture");
        ir::Message fixed{ir::Role::system, {ir::Text{"fixed cache reminder fixture"}}, "s"};
        fixed.prompt_region = ir::Region::stable_system;
        ir::Message user{ir::Role::user, {ir::Text{id}}, "u"};
        user.prompt_region = ir::Region::active_dynamic;
        auto batch = std::get<ir::MessageBatch>(
            ir::NativeValues::seal_messages({std::move(fixed), std::move(user)}));
        auto slice = std::get<ir::MessageSlice>(ir::MessageSlice::select(std::move(batch), 0, 2));
        auto prefix = std::get<ir::FrozenInput>(ir::NativeValues::seal_input({std::move(slice)}));
        m::budget::Input input{
            {"endpoint", scope}, m::budget::BoundaryProfile{1, digest}, "[]", {}, ""};
        input.frozen_input = prefix;
        ir::Policy surface;
        surface.tool_choice = "none";
        input.surface = m::budget::Surface{std::move(surface), {}, scope, "", ""};
        m::HostGenerationPolicyQuery policy{"endpoint",
                                            digest,
                                            1,
                                            {64,
                                             {},
                                             {},
                                             {},
                                             ir::ThinkingSelection::configured,
                                             {m::policy::Configured::unresolved, {}}},
                                            {},
                                            false,
                                            "fixture-time"};
        m::HostCataloguePreparation request{
            std::move(policy),
            {std::move(input), {0, 0, 0, 16, 0, 0, false, false, false, true}},
            false,
            true,
            true,
            true};
        request.require_active_route = true;
        auto prepared = consumer.call<m::HostCataloguePrepared>(std::move(request));
        check(prepared.admission.code == m::HostCatalogCode::ok && prepared.prepared &&
              prepared.prepared->input && !prepared.failure);
        auto estimate = prepared.prepared->input->compact_facts.estimate;
        m::CountProjection layout{0, "", {}, {}, prefix, {}};
        auto opening = consumer.call<m::HostGenerateResult>(m::BoundHumanGenerate{
            {{std::move(*prepared.prepared->input), std::move(layout), 3000, false}, id, false},
            kind,
            false,
            cache_turn});
        if (retired) {
            auto* error = std::get_if<m::Failure>(&opening);
            check(error && error->kind == m::FailureKind::closed &&
                  error->extent == m::Extent::not_submitted);
            return estimate;
        }
        if (auto* failed = std::get_if<m::Failure>(&opening))
            std::cerr << "fixture opening: " << failed->diagnostic << "\n";
        if (auto* failed = std::get_if<m::MountReply>(&opening))
            std::cerr << "fixture mount code: " << static_cast<int>(failed->status.code) << "\n";
        check(std::holds_alternative<m::HostOpened>(opening));
        auto const& opened = std::get<m::HostOpened>(opening);
        check(opened.cache_ownership == (cache_turn.empty()
                                             ? m::HostCacheOwnership::none
                                             : m::HostCacheOwnership::dialogue_turn));
        if (scoped) {
            auto const& evidence = std::get<m::HostOpened>(opening).evidence;
            std::cerr << "paid fixture " << id << " markers="
                      << (evidence.markers     ? evidence.markers->points.size()
                          : evidence.anthropic ? evidence.anthropic->plan.points.size()
                                               : 0)
                      << "\n";
        }
        auto stream = std::get<m::HostOpened>(std::move(opening)).id;
        // No observation before the terminal producer physically joins.
        bool completed = false, terminal = false;
        for (unsigned i = 0; i < 32; ++i) {
            auto observed = consumer.call<m::Observed>(m::AsyncObserve{stream, false});
            check(std::holds_alternative<m::HostObservation>(observed));
            auto& event = std::get<m::HostObservation>(observed).value;
            if (auto* complete = std::get_if<m::Completed>(&event)) {
                if (scoped)
                    std::cerr << "paid fixture usage "
                              << ir::encode_usage_facts(&complete->response->usage).dump() << "\n";
                completed = terminal = true;
                break;
            }
            if (std::holds_alternative<m::Failure>(event)) {
                terminal = true;
                break;
            }
            check(std::holds_alternative<m::Activity>(event));
        }
        check(terminal && completed == success);
        auto before_join = host.read_catalogue_reminder({1, now()});
        check(before_join.code == m::HostCatalogCode::ok &&
              before_join.observation.basis.epoch != id);
        // Only the private test deployment's path is retired here. The
        // still-attached shape/assembly generation must supply the lifetime
        // descriptor, even with the old pathname absent.
        std::error_code file_error;
        if (id == "ordinary") {
            std::filesystem::rename(assembly_path, retired_path, file_error);
            check(!file_error && !std::filesystem::exists(assembly_path));
        }
        m::AsyncHumanClose close{stream};
        close.retain_cache = scoped && id != "cancelled";
        auto joined = consumer.call<m::HumanCloseReceipt>(std::move(close));
        if (id == "ordinary") {
            std::filesystem::rename(retired_path, assembly_path, file_error);
            check(!file_error);
        }
        check(std::holds_alternative<m::Joined>(joined.physical) &&
              joined.accounting.code == m::usage::Code::ok);
        auto& physical = std::get<m::Joined>(joined.physical);
        last_token = physical.keepalive_token;
        check(!joined.cache_retirement);
        if (!cache_turn.empty() && anthropic && success && id != "cancelled")
            check(physical.anthropic.has_value());
        return estimate;
    };
    if (scoped) {
        auto retire = [&](std::string turn) {
            auto result = consumer.call<m::CacheRetireResult>(m::RetireCacheTurn{std::move(turn)});
            check(std::holds_alternative<m::CacheTurnRetired>(result));
            return std::get<m::CacheTurnRetired>(result).scopes;
        };
        auto account = [&] {
            return host.keepalive_account(
                {m::keepalive::Action::snapshot, 0, {}, std::string(64, 'c'), now()});
        };
        run("ordinary", m::HumanGenerateKind::ordinary, true);
        check(retire("ordinary:turn") == (anthropic ? 1u : 0u));
        auto first = account();
        std::cerr << "paid fixture token=" << last_token << " account=" << first.id
                  << " accepted=" << first.accepted << " target=" << first.target
                  << " uncached=" << first.uncached << " ttl=" << first.terms.ttl << "\n";
        if (paid)
            check(last_token && first.accepted && first.target == 49000 && first.uncached == 1000 &&
                  first.terms.ttl == (heartbeat_mode.empty() ? 77u : 10u));
        else
            check(!last_token && !first.accepted);
        auto first_token = last_token;
        m::cache_configuration::Patch paid_mode;
        paid_mode.mode = m::cache_configuration::Mode::keep_alive;
        auto selected_paid = configure_deadline({std::move(paid_mode), "fixture-time"});
        check(selected_paid.paid_deadline.has_value());
        if (paid) {
            auto* plan = std::get_if<m::keepalive::DeadlinePlan>(&*selected_paid.paid_deadline);
            check(plan && plan->key.anchor.catalogue == 1 && plan->key.anchor.epoch == "ordinary" &&
                  plan->key.turn == "ordinary:turn" && plan->key.account == first.id &&
                  plan->key.carrier == first_token &&
                  plan->action == m::keepalive::Decision::heartbeat && plan->target == 49000 &&
                  plan->expires_at == first.expires &&
                  plan->notice_at == first.expires - (heartbeat_mode.empty() ? 15. : 2.));
        } else
            check(std::get<m::keepalive::DeadlineRefusal>(*selected_paid.paid_deadline) ==
                  m::keepalive::DeadlineRefusal::absent);
        if (!heartbeat_mode.empty()) {
            auto plan = std::get<m::keepalive::DeadlinePlan>(*selected_paid.paid_deadline);
            m::PaidHeartbeat action{plan.key, plan.expires_at};
            auto forged = action;
            ++forged.key.carrier;
            auto wrong = consumer.call<m::PaidHeartbeatReceipt>(std::move(forged));
            check(wrong.code == m::PaidHeartbeatCode::refused &&
                  wrong.refusal == m::keepalive::DeadlineRefusal::stale && account().attempts == 0);
            auto early = consumer.call<m::PaidHeartbeatReceipt>(action);
            check(early.code == m::PaidHeartbeatCode::not_due &&
                  early.extent == m::Extent::not_submitted && account().attempts == 0);
            std::this_thread::sleep_for(
                std::chrono::duration<double>(std::max(0., plan.notice_at - now()) + .03));
            m::PaidHeartbeatReceipt result;
            if (heartbeat_mode == "cancel" || heartbeat_mode == "drain") {
                auto pending = host.begin_native_async(m::ModelAsyncInput(action));
                check(bool(pending.status));
                auto duplicate_inflight = consumer.call<m::PaidHeartbeatReceipt>(action);
                check(duplicate_inflight.code == m::PaidHeartbeatCode::busy &&
                      duplicate_inflight.extent == m::Extent::not_submitted);
                check(host.shutdown().status.code == m::RegistryCode::bound_with_work);
                if (heartbeat_mode == "drain") {
                    // The host destructor owns the pending operation and joins its
                    // physical/Book cleanup even though this test abandons the receipt.
                    std::cout << "native paid heartbeat transaction passed\n";
                    return 0;
                }
                auto requested =
                    consumer.call<m::PaidHeartbeatCancelReceipt>(m::PaidHeartbeatCancel{plan.key});
                check(requested.accepted);
                result = std::get<m::PaidHeartbeatReceipt>(consumer.receive(std::move(pending)));
            } else
                result = consumer.call<m::PaidHeartbeatReceipt>(action);
            std::cerr << "heartbeat receipt code=" << static_cast<int>(result.code)
                      << " account=" << result.account.id << " reason=" << result.account.stopped
                      << " extent=" << static_cast<int>(result.extent)
                      << " accounting=" << static_cast<int>(result.accounting)
                      << " estimated=" << result.account.last_cost << "\n";
            if (result.failure)
                std::cerr << "heartbeat failure: " << result.failure->diagnostic << "\n";
            check(result.accounting == m::usage::Code::ok && result.accounted &&
                  result.account.id == first.id && result.account.attempts == 1 &&
                  !result.physical_cleanup && !result.carrier_cleanup);
            std::uint64_t expected_human_requests = 1;
            if (heartbeat_mode == "success" || heartbeat_mode.starts_with("hot_")) {
                check(result.code == m::PaidHeartbeatCode::renewed && result.account.accepted &&
                      result.account.renewals == 1 && result.extent == m::Extent::submitted &&
                      result.account.expires > first.expires && !result.account.release_carrier);
                auto renewed = configure_deadline({});
                auto& next = std::get<m::keepalive::DeadlinePlan>(*renewed.paid_deadline);
                check(next.key == plan.key && next.expires_at == result.account.expires &&
                      next.renewals == 1 && next.attempts == 1);
                check(renewed.reminder->observation.remaining > 7.);
                check(result.account.last_cost == (anthropic ? 7125. : 7128.));
                if (heartbeat_mode.starts_with("hot_")) {
                    using Check = m::budget::PaidHotCompactCheck;
                    check(next.action == m::keepalive::Decision::compact);
                    m::budget::PaidHotCompact hot{next.key, next.expires_at};
                    ir::Message fixed{ir::Role::system,
                                      {ir::Text{heartbeat_mode == "hot_mismatch"
                                                    ? "changed fixed cache reminder fixture"
                                                    : "fixed cache reminder fixture"}},
                                      "s"};
                    fixed.prompt_region = ir::Region::stable_system;
                    ir::Message user{ir::Role::user, {ir::Text{"ordinary"}}, "u"};
                    user.prompt_region = ir::Region::settled_history;
                    ir::Message answer{ir::Role::assistant, {ir::Text{"fixture answer"}}, "a"};
                    answer.prompt_region = ir::Region::settled_history;
                    auto batch = std::get<ir::MessageBatch>(ir::NativeValues::seal_messages(
                        {std::move(fixed), std::move(user), std::move(answer)}));
                    auto selected = std::get<ir::MessageSlice>(
                        ir::MessageSlice::select(std::move(batch), 0, 3));
                    auto prefix = std::get<ir::FrozenInput>(
                        ir::NativeValues::seal_input({std::move(selected)}));
                    ir::Message tail{
                        ir::Role::user,
                        {ir::Text{
                            "Produce a bounded continuity checkpoint for the preceding conversation."}},
                        "compact:request"};
                    tail.semantic_kind = "compaction_request";
                    auto encoded = std::get<ir::Json>(ir::encode_message(&tail));
                    m::budget::Input budget{{"endpoint", "pal:resident"},
                                            m::budget::BoundaryProfile{1, digest},
                                            "[]",
                                            {},
                                            ""};
                    budget.frozen_input = prefix;
                    ir::Policy surface;
                    surface.tool_choice = "none";
                    budget.surface =
                        m::budget::Surface{std::move(surface),
                                           {},
                                           "pal:resident",
                                           "",
                                           ir::Json::array({std::move(encoded)}).dump()};
                    m::HostGenerationPolicyQuery policy{"endpoint",
                                                        digest,
                                                        1,
                                                        {64,
                                                         {},
                                                         {},
                                                         {},
                                                         ir::ThinkingSelection::configured,
                                                         {m::policy::Configured::unresolved, {}}},
                                                        {},
                                                        false,
                                                        "fixture-time"};
                    m::HostCataloguePreparation request{
                        std::move(policy),
                        {std::move(budget), {0, 0, 0, 16, 0, 0, false, false, false, true}},
                        false,
                        true,
                        true,
                        true};
                    request.require_active_route = true;
                    request.semantic_checkpoint = true;
                    request.hot_compact = hot;
                    auto early = consumer.call<m::HostCataloguePrepared>(request);
                    check(early.hot_compact == Check::not_due && !early.prepared &&
                          !account().claimed);
                    auto foreign = request;
                    ++foreign.hot_compact->key.carrier;
                    check(consumer.call<m::HostCataloguePrepared>(std::move(foreign)).hot_compact ==
                          Check::stale);
                    auto unbound = request;
                    unbound.semantic_checkpoint = false;
                    check(consumer.call<m::HostCataloguePrepared>(std::move(unbound))
                              .admission.code == m::HostCatalogCode::invalid);
                    auto verification = request;
                    verification.budget.limits.verify = true;
                    check(consumer.call<m::HostCataloguePrepared>(std::move(verification))
                              .admission.code == m::HostCatalogCode::invalid);
                    std::this_thread::sleep_for(
                        std::chrono::duration<double>(std::max(0., next.notice_at - now()) + .03));
                    auto cold = request;
                    cold.hot_compact.reset();
                    check(consumer.call<m::HostCataloguePrepared>(std::move(cold)).admission.code ==
                          m::HostCatalogCode::invalid);
                    auto disabled = m::cache_configuration::Patch{};
                    disabled.enabled = false;
                    configure_deadline({std::move(disabled), "fixture-time"});
                    check(consumer.call<m::HostCataloguePrepared>(request).hot_compact ==
                          Check::no_action);
                    auto enabled = m::cache_configuration::Patch{};
                    enabled.enabled = true;
                    configure_deadline({std::move(enabled), "fixture-time"});
                    auto expiry_probe = request;
                    auto prepared = consumer.call<m::HostCataloguePrepared>(std::move(request));
                    check(prepared.admission.code == m::HostCatalogCode::ok && prepared.prepared &&
                          prepared.prepared->input && prepared.hot_compact == Check::ok &&
                          prepared.prepared->input->hot_compact == hot && !account().claimed);
                    m::CountProjection layout{0, "", {}, {}, prefix, {}};
                    m::BoundRetainedGenerate bound{
                        {std::move(*prepared.prepared->input), std::move(layout), 3000, false},
                        "hot",
                        false};
                    auto bypass = consumer.call<m::HostGenerateResult>(bound);
                    check(std::holds_alternative<m::Failure>(bypass) &&
                          std::get<m::Failure>(bypass).extent == m::Extent::not_submitted &&
                          !account().claimed);
                    auto opaque_bypass = host.begin_compact({bound.opening.seed, false, false, {}});
                    check(std::holds_alternative<m::Failure>(opaque_bypass) &&
                          std::get<m::Failure>(opaque_bypass).extent == m::Extent::not_submitted &&
                          !account().claimed);
                    if (heartbeat_mode == "hot_preflight") {
                        std::this_thread::sleep_for(std::chrono::duration<double>(
                            std::max(0., hot.expires_at - now()) + .03));
                        check(consumer.call<m::HostCataloguePrepared>(std::move(expiry_probe))
                                  .hot_compact == Check::expired);
                    } else {
                        auto opening = consumer.call<m::HostGenerateResult>(
                            m::BoundHumanGenerate{bound, m::HumanGenerateKind::semantic_compact});
                        if (auto* failure = std::get_if<m::Failure>(&opening))
                            std::cerr << "hot opening failure: " << failure->diagnostic << "\n";
                        if (heartbeat_mode == "hot_mismatch") {
                            auto* failed = std::get_if<m::Failure>(&opening);
                            check(failed && failed->extent == m::Extent::not_submitted &&
                                  !account().accepted);
                        } else {
                            check(std::holds_alternative<m::HostOpened>(opening) &&
                                  account().claimed);
                            auto stream = std::get<m::HostOpened>(std::move(opening)).id;
                            check(host.shutdown().status.code == m::RegistryCode::bound_with_work);
                            if (heartbeat_mode == "hot_drain") {
                                // The exact prepared, unsubmitted stream is still owned.
                                // Destructor drain must close it without consuming a pull.
                                std::cout << "native paid heartbeat transaction passed\n";
                                return 0;
                            }
                            auto duplicate =
                                consumer.call<m::HostGenerateResult>(m::BoundHumanGenerate{
                                    std::move(bound), m::HumanGenerateKind::semantic_compact});
                            check(std::holds_alternative<m::Failure>(duplicate) &&
                                  std::get<m::Failure>(duplicate).extent ==
                                      m::Extent::not_submitted);
                            if (heartbeat_mode == "hot_expire")
                                std::this_thread::sleep_for(std::chrono::duration<double>(
                                    std::max(0., hot.expires_at - now()) + .03));
                            if (heartbeat_mode == "hot_disable") {
                                m::cache_configuration::Patch disable;
                                disable.enabled = false;
                                configure_deadline({std::move(disable), "fixture-time"});
                            }
                            if (heartbeat_mode == "hot_cancel") {
                                auto signalled =
                                    consumer.call<m::CancelResult>(m::AsyncCancel{stream});
                                check(std::holds_alternative<m::CancelSignalled>(signalled));
                            }
                            const bool should_submit = heartbeat_mode == "hot_submit";
                            if (heartbeat_mode != "hot_close") {
                                bool terminal = false, completed = false;
                                for (unsigned i = 0; i < 32; ++i) {
                                    auto observed =
                                        consumer.call<m::Observed>(m::AsyncObserve{stream, false});
                                    check(std::holds_alternative<m::HostObservation>(observed));
                                    auto& event = std::get<m::HostObservation>(observed).value;
                                    if (std::holds_alternative<m::Completed>(event)) {
                                        terminal = completed = true;
                                        break;
                                    }
                                    if (auto* failed = std::get_if<m::Failure>(&event)) {
                                        std::cerr
                                            << "hot observation failure: " << failed->diagnostic
                                            << "\n";
                                        check(!should_submit &&
                                              failed->extent == m::Extent::not_submitted);
                                        terminal = true;
                                        break;
                                    }
                                    check(std::holds_alternative<m::Activity>(event));
                                }
                                check(terminal && completed == should_submit);
                            }
                            auto closed =
                                consumer.call<m::HumanCloseReceipt>(m::AsyncHumanClose{stream});
                            check(std::holds_alternative<m::Joined>(closed.physical) &&
                                  closed.accounting.code == m::usage::Code::ok &&
                                  closed.accounting.accepted && closed.cache_retirement &&
                                  std::holds_alternative<m::CacheTurnRetired>(
                                      *closed.cache_retirement));
                            check(!account().accepted &&
                                  !std::get<m::Joined>(closed.physical).keepalive_token);
                            expected_human_requests = 2;
                        }
                    }
                }
            } else {
                check(result.code == m::PaidHeartbeatCode::stopped && !result.account.accepted &&
                      !result.account.renewals && result.account.release_carrier);
                auto stopped = configure_deadline({});
                check(
                    stopped.paid_deadline &&
                    std::holds_alternative<m::keepalive::DeadlineRefusal>(*stopped.paid_deadline));
            }
            auto duplicate = consumer.call<m::PaidHeartbeatReceipt>(std::move(action));
            check(duplicate.code == m::PaidHeartbeatCode::refused &&
                  duplicate.extent == m::Extent::not_submitted);
            auto ledger = host.apply_usage(m::usage::ReadSnapshot{});
            check(ledger.snapshot &&
                  ledger.snapshot->total.request_count == expected_human_requests &&
                  ledger.snapshot->keepalive.request_count == 1);
            check(std::abs(ledger.snapshot->estimated_keepalive_cost -
                           result.account.last_cost * result.account.terms.price / 1000000.) <
                  1e-12);
            if (heartbeat_mode == "missing_usage" || heartbeat_mode == "provider_failure")
                check(result.account.last_cost == 7201.);
            check(bool(host.shutdown()));
            std::cout << "native paid heartbeat transaction passed\n";
            return 0;
        }
        m::cache_configuration::Patch disabled_paid;
        disabled_paid.enabled = false;
        auto disabled = configure_deadline({std::move(disabled_paid), "fixture-time"});
        check(disabled.paid_deadline &&
              std::get<m::keepalive::DeadlineRefusal>(*disabled.paid_deadline) ==
                  m::keepalive::DeadlineRefusal::disabled);
        m::cache_configuration::Patch enabled_paid;
        enabled_paid.enabled = true;
        auto enabled = configure_deadline({std::move(enabled_paid), "fixture-time"});
        if (paid)
            check(std::get<m::keepalive::DeadlinePlan>(*enabled.paid_deadline).expires_at ==
                  first.expires);
        run("ordinary", m::HumanGenerateKind::ordinary, false, true);
        check(account().id == first.id); // retired turn cannot displace an anchor
        run("side", m::HumanGenerateKind::side_question, true);
        check(!last_token && account().id == first.id);
        run("replacement", m::HumanGenerateKind::ordinary, true);
        check(retire("replacement:turn") == (anthropic ? 1u : 0u));
        if (paid) {
            check(last_token && last_token != first_token && account().id != first.id);
            auto replaced = configure_deadline({});
            auto& plan = std::get<m::keepalive::DeadlinePlan>(*replaced.paid_deadline);
            check(plan.key.anchor.epoch == "replacement" && plan.key.turn == "replacement:turn" &&
                  plan.key.carrier == last_token && plan.key.account == account().id);
        } else
            check(!last_token && !account().accepted);
        run("unreported", m::HumanGenerateKind::ordinary, true);
        check(retire("unreported:turn") == (anthropic ? 1u : 0u));
        check(!last_token && !account().accepted);
        auto no_paid = configure_deadline({});
        check(no_paid.paid_deadline &&
              std::holds_alternative<m::keepalive::DeadlineRefusal>(*no_paid.paid_deadline));
        run("cancelled", m::HumanGenerateKind::ordinary, true);
        check(retire("cancelled:turn") == (anthropic ? 1u : 0u));
        check(!last_token && !account().accepted);
        run("failed", m::HumanGenerateKind::ordinary, false);
        check(retire("failed:turn") == (anthropic ? 1u : 0u));
        check(!last_token && !account().accepted);

        // Like two tool-loop rounds: the first stream is fully joined before
        // opening a fresh response on the same turn-owned cache plan.
        run("multi-1", m::HumanGenerateKind::ordinary, true, false, "multi:turn");
        run("multi-2", m::HumanGenerateKind::ordinary, true, false, "multi:turn");
        check(retire("multi:turn") == (anthropic ? 1u : 0u));
        run("multi-3", m::HumanGenerateKind::ordinary, false, true, "multi:turn");
        // Interrupted after a joined round, with no successor stream.
        run("interrupted-1", m::HumanGenerateKind::ordinary, true, false, "interrupted:turn");
        check(retire("interrupted:turn") == (anthropic ? 1u : 0u));
        run("interrupted-2", m::HumanGenerateKind::ordinary, false, true, "interrupted:turn");
        check(bool(host.shutdown()));
        std::cout << "native joined paid cache passed\n";
        return 0;
    }
    run("ordinary", m::HumanGenerateKind::ordinary, true);
    auto observed = host.read_catalogue_reminder({1, now()}).observation;
    check(observed.present && observed.eligible && observed.provider_tokens &&
          observed.basis.epoch == "ordinary" && observed.basis.ttl == 600 &&
          observed.basis.source == "endpoint_policy" && observed.context_tokens == 50000);
    const auto before_clock = now();
    auto planned = configure_deadline({});
    const auto after_clock = now();
    check(planned.deadline && planned.reminder &&
          planned.reminder->observation.basis.epoch == "ordinary");
    auto schedule = std::get<m::reminder::DeadlinePlan>(*planned.deadline);
    check(schedule.key.catalogue == 1 && schedule.key.epoch == "ordinary" &&
          schedule.key.binding == std::string(64, 'c') && schedule.context_tokens == 50000 &&
          schedule.expires_at > before_clock && schedule.expires_at <= after_clock + 600. &&
          schedule.expires_at - schedule.notice_at == 300.);
    m::cache_configuration::Patch disabling;
    disabling.enabled = false;
    auto disabled = configure_deadline({std::move(disabling), "fixture-time"});
    check(disabled.deadline && std::get<m::reminder::DeadlineRefusal>(*disabled.deadline) ==
                                   m::reminder::DeadlineRefusal::disabled);
    m::cache_configuration::Patch enabling;
    enabling.enabled = true;
    auto enabled = configure_deadline({std::move(enabling), "fixture-time"});
    check(enabled.deadline &&
          std::get<m::reminder::DeadlinePlan>(*enabled.deadline).key == schedule.key);
    check(std::abs(std::get<m::reminder::DeadlinePlan>(*enabled.deadline).expires_at -
                   schedule.expires_at) < 0.001);
    run("side", m::HumanGenerateKind::side_question, true);
    check(host.read_catalogue_reminder({1, now()}).observation.basis.epoch == "ordinary");
    auto estimate = run("unreported", m::HumanGenerateKind::ordinary, true);
    observed = host.read_catalogue_reminder({1, now()}).observation;
    check(observed.present && observed.eligible && !observed.provider_tokens &&
          observed.basis.epoch == "unreported" && observed.context_tokens == estimate &&
          estimate > 0);
    run("failed", m::HumanGenerateKind::ordinary, false);
    check(host.read_catalogue_reminder({1, now()}).observation.basis.epoch == "unreported");
    auto insufficient = configure_deadline({});
    check(insufficient.deadline && std::get<m::reminder::DeadlineRefusal>(*insufficient.deadline) ==
                                       m::reminder::DeadlineRefusal::insufficient_context);

    check(bool(host.shutdown()));
    std::cout << "native joined cache reminder passed\n";
    return 0;
}

int main(int argc, char** argv) {
    if (argc == 5 && std::string_view(argv[1]) == "--human-reminder-generation")
        return human_reminder_generation(argv[2], argv[3], argv[4]);
    if (argc == 5 && std::string_view(argv[1]) == "--human-paid-generation")
        return human_reminder_generation(argv[2], argv[3], argv[4], true);
    if (argc == 5 && std::string_view(argv[1]) == "--human-paid-anthropic")
        return human_reminder_generation(argv[2], argv[3], argv[4], true, true);
    if (argc == 5 && std::string_view(argv[1]) == "--human-unpriced-anthropic")
        return human_reminder_generation(argv[2], argv[3], argv[4], false, true);
    if (argc == 6 && std::string_view(argv[1]) == "--human-paid-heartbeat")
        return human_reminder_generation(argv[2], argv[3], argv[4], true, false, argv[5]);
    if (argc == 6 && std::string_view(argv[1]) == "--human-paid-heartbeat-anthropic")
        return human_reminder_generation(argv[2], argv[3], argv[4], true, true, argv[5]);
    if (argc == 2 && std::string_view(argv[1]) == "--compact-decimals") {
        std::cout << ir::Json(*m::compact::native_decimal_ranges()).dump();
        return 0;
    }
    if (argc == 6 && std::string_view(argv[1]) == "--bound-opaque")
        return bound_opaque(argv[2], argv[3], argv[4], argv[5]);
    if ((argc == 5 || (argc == 6 && std::string_view(argv[4]) == "reminder-catalogue")) &&
        std::string_view(argv[1]) == "--endpoint-policies") {
        m::ModelHostPort host(2);
        check(bool(host.status()));
        auto before = host.read_endpoint_policies({});
        check(before.code == m::HostEndpointPolicyCode::storage &&
              before.storage == m::settings::Code::unavailable && before.rows.empty());
        check(bool(host.apply_settings(m::settings::Configure{argv[2]})));
        auto root = std::filesystem::path(argv[3]);
        auto mode = std::string_view(argv[4]);
        auto artifact = [&](std::string name, std::string revision = "fixture-image-v1") {
            auto path = (root / ("pal_model_" + name + ".so")).string();
            return m::ColdImageArtifact{std::move(name), std::move(path), std::move(revision)};
        };
        m::HostEndpointPolicyQuery query;
        query.shapes = {artifact("openai_response"), artifact("openai_completion"),
                        artifact("anthropic_messages"), artifact("gemini_interactions")};
        query.assemblies = {artifact("default_assembly",
                                     mode == "revision" ? "fixture-image-v2" : "fixture-image-v1"),
                            artifact("gemini_assembly"), artifact("deepseek_assembly"),
                            artifact("chatgpt_assembly")};
        query.strategies = {artifact("common_strategies")};
        query.selections = {
            {"fixture-Unicode/模型", "default_assembly", "common_strategies"},
            {"openai-gpt-6.2-sol", "default_assembly", "common_strategies"},
            {"anthropic-claude-sonnet-5-5", "default_assembly", "common_strategies"},
            {"mirror-gpt-6.2-sol", "default_assembly", "common_strategies"},
            {"openai-gpt-5.6-sol", "default_assembly", "common_strategies"},
            {"openai-gpt-5.6-terra", "default_assembly", "common_strategies"},
            {"openai-gpt-5.6-luna", "default_assembly", "common_strategies"},
            {"foreign-gpt-5.6-sol", "default_assembly", "common_strategies"},
            {"google-gemini-3.1-pro-preview", "gemini_assembly", "common_strategies"}};
        if (mode == "missing")
            query.selections.pop_back();
        if (mode == "conflicting")
            query.selections[0].assembly = "deepseek_assembly";
        if (mode == "duplicate")
            query.shapes.push_back(query.shapes.front());
        if (mode == "wrong-image")
            query.assemblies[0].path = query.shapes[0].path;
        if (mode == "wrong-assembly-name")
            query.assemblies[0].path = query.assemblies[1].path;
        if (mode.starts_with("declared")) {
            query.declared_transport =
                m::ColdDeclaredTransport{mode == "declared-bad-transport" ? " " : "", false};
            if (mode != "declared-ambiguous")
                query.selections.clear();
            if (mode == "declared-wrong-image")
                query.assemblies[0].path = query.shapes[0].path;
        }
        if (mode == "catalogue" || mode == "declared-catalogue" || mode == "reminder-catalogue") {
            auto published = host.configure_persisted_catalogue({0, query});
            check(std::holds_alternative<m::HostCatalogReceipt>(published));
            auto first = std::get<m::HostCatalogReceipt>(std::move(published));
            check(first.code == m::HostCatalogCode::ok && first.generation == 1);
            auto initial_reminder = host.read_catalogue_reminder({1, 10.});
            check(initial_reminder.code == m::HostCatalogCode::ok &&
                  initial_reminder.reason == m::HostCatalogueReminderReason::no_active_endpoint);
            if (mode == "reminder-catalogue") {
                auto selection = host.capture_catalogue_settings({1, false, "fixture-time"});
                check(selection.code == m::HostCatalogCode::ok && selection.setting.view &&
                      selection.setting.view->active == "openai-gpt-6.2-sol");
                auto absent = host.read_catalogue_reminder({1, 10.});
                check(absent.code == m::HostCatalogCode::ok &&
                      absent.reason == m::HostCatalogueReminderReason::observed &&
                      !absent.observation.present);
                auto saved = host.cache_reminder(
                    {m::reminder::Action::success,
                     {"pal:resident", argv[5], "fixture-epoch", "openai-gpt-6.2-sol", "gpt-6.2-sol",
                      "openai", "provider_policy", 1800, 100, 10.},
                     10.,
                     "fixture-time",
                     true,
                     50000,
                     8});
                check(saved.code == m::reminder::Code::ok);
                auto observed = host.read_catalogue_reminder({1, 40.});
                check(observed.code == m::HostCatalogCode::ok && observed.observation.present &&
                      observed.observation.eligible &&
                      observed.observation.basis.epoch == "fixture-epoch" &&
                      observed.observation.remaining == 1770. &&
                      observed.observation.context_tokens == 50000);
                check(host.read_catalogue_reminder({0, 40.}).code == m::HostCatalogCode::stale);
                check(bool(host.shutdown()));
                std::cout << "cold reminder observation passed\n";
                return 0;
            }
            auto view = host.read_catalogue_view({1});
            check(view.code == m::HostCatalogCode::ok && view.entries.size() == first.count);
            auto rows = ir::Json::array();
            std::vector<m::replay::CatalogBinding> bindings;
            for (auto& entry : view.entries) {
                auto actual = host.read_catalogue_binding({1, entry.endpoint, false});
                check(actual.code == m::HostCatalogCode::ok && actual.binding &&
                      actual.compact_route && actual.compact_route->visible_tokens);
                auto meta = host.read_catalogue_metadata({1, entry.endpoint, false});
                check(meta.code == m::HostCatalogCode::ok && meta.snapshot);
                auto parsed = ir::parse_json(*meta.snapshot);
                check(std::holds_alternative<ir::Json>(parsed));
                auto replay =
                    host.catalog_replay_policy({entry.endpoint, actual.binding->digest, 1, {}});
                check(replay.code == m::HostCatalogCode::ok && replay.pin);
                rows.push_back({{"endpoint", entry.endpoint},
                                {"digest", actual.binding->digest},
                                {"metadata", std::get<ir::Json>(std::move(parsed))},
                                {"compact_mode",
                                 actual.compact_route->mode == m::HostCompactMode::opaque_window
                                     ? "opaque_window"
                                     : "semantic_checkpoint"},
                                {"compact_visible_tokens", actual.compact_route->visible_tokens},
                                {"accepted", replay.pin->policy()->accepted.size()}});
                bindings.push_back(*actual.binding);
            }
            // Refused candidate must not publish any part of its new generation.
            auto bad = query;
            bad.shapes[0].path = bad.shapes[1].path;
            auto refused = host.configure_persisted_catalogue({1, std::move(bad)});
            check(std::holds_alternative<m::HostEndpointPolicyInventory>(refused) &&
                  std::get<m::HostEndpointPolicyInventory>(refused).code ==
                      m::HostEndpointPolicyCode::assembly_refused);
            check(host.read_catalogue_view({1}).entries.size() == first.count);
            auto stale = host.configure_persisted_catalogue({0, query});
            check(std::get<m::HostCatalogReceipt>(stale).code == m::HostCatalogCode::stale);
            auto replacement = host.configure_persisted_catalogue({1, std::move(query)});
            auto second = std::get<m::HostCatalogReceipt>(std::move(replacement));
            check(second.code == m::HostCatalogCode::ok && second.generation == 2 &&
                  second.count == first.count);
            check(host.read_catalogue_view({1}).code == m::HostCatalogCode::stale);
            for (auto const& binding : bindings)
                check(host.catalog_replay_policy(
                              {binding.endpoint, binding.digest, binding.generation, {}})
                          .code == m::HostCatalogCode::stale);
            std::cout
                << ir::Json{{"rows", std::move(rows)}, {"generation", second.generation}}.dump();
            return 0;
        }
        auto result = host.read_endpoint_policies(std::move(query));
        auto out = ir::Json::array();
        for (auto& row : result.rows) {
            auto& policy = row.policy.value;
            auto const& route = policy.route;
            auto allowed = row.policy.effort_allowed ? ir::Json(*row.policy.effort_allowed)
                                                     : ir::Json(nullptr);
            out.push_back(
                {{"endpoint_id", row.declaration.persisted.endpoint_id},
                 {"origin", row.replay_origin},
                 {"digest", row.configuration_digest},
                 {"declaration_digest", row.declaration_digest},
                 {"assembly", row.assembly.identity},
                 {"shape", row.shape.identity},
                 {"strategy", row.strategy.identity},
                 {"mode", policy.mode},
                 {"dialect", policy.dialect},
                 {"affinity", policy.affinity},
                 {"wire_options", std::move(policy.wire_options)},
                 {"cold_options", policy.cold ? policy.cold->mount_options : ir::Json(nullptr)},
                 {"paid_carrier_capture", policy.cold && policy.cold->paid_carrier_capture},
                 {"cache_turn_plan", policy.cold && policy.cold->cache_turn_plan},
                 {"effort_allowed", std::move(allowed)},
                 {"effort_append", std::move(row.policy.effort_append)},
                 {"route",
                  {{"counter", route.counter},
                   {"compact", route.compact},
                   {"window", route.physical_window},
                   {"max_input", route.max_input},
                   {"standard", route.standard_input}}}});
            if (mode == "declared-export") {
                auto const& r = row.declaration.persisted;
                for (auto ttl : {"30m", "5m", "1h"}) {
                    m::CacheLifetimeQuery q{r.provider,  r.model_id,  r.wire_shape, r.base_url,
                                            r.auth_kind, r.transport, {ttl}};
                    auto cache_config = row.declaration.request_capabilities.value(
                        "prompt_cache", ir::Json::object());
                    auto terms = m::declared_paid_terms(&cache_config);
                    check(terms.has_value());
                    q.paid_terms = *terms;
                    auto l = host.cache_lifetime({row.assembly.path, std::move(q)});
                    check(bool(l));
                    if (auto t = l.value.paid)
                        out.back()["paid"][ttl] = {t->read,  t->write, t->output,
                                                   t->price, t->ttl,   t->output_limit};
                }
            }
        }
        std::cout << ir::Json{{"code", static_cast<unsigned>(result.code)},
                              {"storage", static_cast<unsigned>(result.storage)},
                              {"image_code", static_cast<unsigned>(result.image_status.code)},
                              {"refused", result.refused},
                              {"diagnostic", result.diagnostic},
                              {"rows", std::move(out)}}
                         .dump();
        return 0;
    }
    if (argc == 4 && std::string_view(argv[1]) == "--endpoint-declarations") {
        m::ModelHostPort host(2);
        check(bool(host.status()));
        auto before = host.read_endpoint_declarations({true});
        check(before.code == m::settings::Code::unavailable && before.rows.empty());
        auto configured = host.apply_settings(m::settings::Configure{argv[2]});
        check(bool(configured));
        auto result = host.read_endpoint_declarations({std::string_view(argv[3]) == "enabled"});
        auto rows = ir::Json::array();
        // Private test serialization of synthetic data only; the actual port
        // neither logs nor serializes deployment capabilities or credentials.
        for (auto& declaration : result.rows) {
            auto& row = declaration.persisted;
            auto image = ir::Json(nullptr);
            if (declaration.image) {
                auto& item = *declaration.image;
                image = {{"assembly", item.assembly},
                         {"common_strategy", item.common_strategy},
                         {"replay_contract", item.replay_contract},
                         {"features", item.features},
                         {"options", std::move(item.options)}};
            }
            rows.push_back({{"endpoint_id", row.endpoint_id},
                            {"provider", row.provider},
                            {"model_id", row.model_id},
                            {"wire_shape", row.wire_shape},
                            {"transport", row.transport},
                            {"enabled", row.enabled},
                            {"priority", row.priority},
                            {"thinking_levels_blob", std::move(declaration.levels)},
                            {"default_thinking_level", declaration.default_level},
                            {"input_modalities_blob", std::move(declaration.input_modalities)},
                            {"output_modalities_blob", std::move(declaration.output_modalities)},
                            {"capabilities_wire", row.capabilities_blob},
                            {"request_capabilities", std::move(declaration.request_capabilities)},
                            {"image", std::move(image)}});
        }
        std::cout << ir::Json{{"code", static_cast<unsigned>(result.code)},
                              {"field", static_cast<unsigned>(result.field)},
                              {"refused", result.refused},
                              {"diagnostic", result.diagnostic},
                              {"rows", std::move(rows)}}
                         .dump();
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--bound-access-refusal") {
        m::ModelHostPort host(2);
        check(bool(host.status()));
        NativeConsumer consumer(host);
        m::HostEndpointFacts endpoint{"endpoint", "fixture-digest", "fixture-origin"};
        endpoint.replay_policy = m::replay::Policy{{"openai_completion", "endpoint", "offline"},
                                                   endpoint.replay_origin,
                                                   {},
                                                   {},
                                                   {"off"},
                                                   false};
        endpoint.replay_policy->accepted.insert(endpoint.replay_policy->target);
        endpoint.declared_levels = {"off"};
        endpoint.generation_rules =
            m::HostGenerationRules{64, {}, std::vector<std::string>{"off"}, "off"};
        m::MountInput source{"shape.so",
                             "endpoint",
                             "offline",
                             "https://fixture.invalid",
                             "openai_completion",
                             "scope",
                             "{}",
                             "",
                             {},
                             true,
                             "assembly.so",
                             "strategy.so"};
        m::HostAccessSelection access{source.assembly_image,
                                      {source.endpoint_id, source.model_id, source.base_url,
                                       source.shape, "local_provider_auth", "http", "", ""}};
        endpoint.mount.emplace(std::move(source));
        endpoint.access = access;
        auto catalogue = host.configure_catalog({0, {std::move(endpoint)}, true});
        check(catalogue.code == m::HostCatalogCode::ok && catalogue.generation == 1);
        auto wrong = access;
        wrong.input.credential_ref = "different-reference";
        auto refused = host.prepare_selection({std::move(wrong), {}, "off", "fixture-digest", 1});
        check(refused.code == m::HostSelectionCode::invalid && !refused.access_settled &&
              !refused.settings_committed && !refused.ticket);
        auto foreign =
            consumer.call<m::ModelControlResult>(m::ModelControlInput(m::HostBoundSelectionCommit{
                {{0, 1, "endpoint", "fixture-digest"}, {}, "off"}, "fixture-time"}));
        auto selection = std::get<m::HostSelectionReceipt>(std::move(foreign));
        check(selection.code == m::HostSelectionCode::conflict && !selection.access_settled &&
              !selection.settings_committed && !selection.ticket);
        // Exact descriptor reaches the real settings guard, not a fake success.
        auto exact = host.prepare_selection({std::move(access), {}, "off", "fixture-digest", 1});
        check(exact.code == m::HostSelectionCode::storage && !exact.access_settled &&
              !exact.settings_committed && !exact.ticket);
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--async-abandon") {
        m::ModelHostPort host(2);
        check(bool(host.status()));
        auto pending = host.begin_native_async(m::AsyncObserve{{999}});
        check(bool(pending.status) && pending.fd >= 0);
        // The private test deliberately loses the consumer. The destructor
        // must join its producer before reporting the abandoned exact receipt.
        return 0;
    }
    if (argc == 4 && (std::string_view(argv[1]) == "--typed-catalogue" ||
                      std::string_view(argv[1]) == "--typed-async" ||
                      std::string_view(argv[1]) == "--typed-async-stream")) {
        auto async = std::string_view(argv[1]) != "--typed-catalogue";
        auto stream = std::string_view(argv[1]) == "--typed-async-stream";
        m::ModelHostPort host(4);
        check(bool(host.status()));
        NativeConsumer consumer(host);
        // The exact same catalogue/shape service as the resident extension,
        // but all semantic and policy values here are authored in native C++.
        auto digest = std::string(64, 'a');
        m::HostEndpointFacts endpoint{"endpoint", digest, "fixture-origin"};
        endpoint.replay_policy = m::replay::Policy{
            {"openai_completion", "endpoint", "offline"},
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
        endpoint.generation_rules =
            m::HostGenerationRules{64, {}, std::vector<std::string>{"off"}, "off"};
        endpoint.budget_rules = m::HostBudgetRules{4096, 4096, 4096, 4096, false};
        endpoint.supports_vision = false;
        endpoint.recovery_rules = m::HostRecoveryRules{false, 0, 0, 0};
        auto catalog = host.configure_catalog({0, {std::move(endpoint)}});
        check(catalog.code == m::HostCatalogCode::ok && catalog.generation == 1);
        auto batch = ir::NativeValues::seal_messages(
            {ir::Message{ir::Role::user, {ir::Text{"typed native user"}}, "u"}});
        check(std::holds_alternative<ir::MessageBatch>(batch));
        auto pin = std::get<ir::MessageBatch>(std::move(batch));
        auto slice = ir::MessageSlice::select(std::move(pin), 0, 1);
        check(std::holds_alternative<ir::MessageSlice>(slice));
        auto active =
            ir::NativeValues::seal_active_input({std::get<ir::MessageSlice>(std::move(slice))});
        check(std::holds_alternative<ir::ActiveInput>(active));
        m::budget::Input input{{"endpoint", "pal:resident"},
                               m::budget::BoundaryProfile{catalog.generation, digest},
                               "[]",
                               {},
                               ""};
        input.active_input = std::get<ir::ActiveInput>(std::move(active));
        ir::Policy authored;
        authored.tool_choice = "none";
        input.surface = m::budget::Surface{std::move(authored), "offline", "pal:resident", "", ""};
        m::HostGenerationPolicyQuery query{"endpoint",
                                           digest,
                                           catalog.generation,
                                           {64,
                                            {},
                                            {},
                                            {},
                                            ir::ThinkingSelection::lowest_supported,
                                            {m::policy::Configured::selected, {}}},
                                           {},
                                           false,
                                           ""};
        m::HostCataloguePreparation operation{
            query, {std::move(input), {0, 0, 0, 16, 0, 0, false, false, false, true}},
            false, true,
            true,  true};
        auto stale = operation;
        stale.policy.digest = std::string(64, 'b');
        stale.budget.request.boundary =
            m::budget::BoundaryProfile{catalog.generation, stale.policy.digest};
        if (async) {
            std::array<m::ModelAsyncOpened, 4> admitted;
            for (auto& ticket : admitted) {
                ticket = host.begin_native_async(stale);
                check(bool(ticket.status) && ticket.fd >= 0);
            }
            check(host.begin_native_async(stale).status.code == m::PollCode::overflow);
            m::ModelAsyncOpened foreign;
            m::PollStatus foreign_take;
            std::thread other([&] {
                foreign = host.begin_native_async(stale);
                foreign_take = host.take_native_async(admitted[0].ticket).status;
            });
            other.join();
            check(foreign.status.code == m::PollCode::wrong_owner &&
                  foreign_take.code == m::PollCode::wrong_owner);
            {
                m::ModelHostPort other_host(1);
                check(other_host.take_native_async(admitted[0].ticket).status.code ==
                      m::PollCode::stale);
            }
            for (auto ticket : admitted) {
                auto refused = std::get<m::HostCataloguePrepared>(consumer.receive(ticket));
                check(refused.admission.code == m::HostCatalogCode::stale && !refused.prepared);
            }
        } else {
            auto refused = host.prepare_catalogue_request(stale);
            check(refused.admission.code == m::HostCatalogCode::stale && !refused.prepared);
        }
        auto prepare = [&](m::HostCataloguePreparation input) {
            return async ? consumer.call<m::HostCataloguePrepared>(std::move(input))
                         : host.prepare_catalogue_request(std::move(input));
        };
        auto generate = [&](m::RetainedGenerate input) {
            return async ? consumer.call<m::HostGenerateResult>(std::move(input))
                         : host.generate_retained(std::move(input));
        };
        auto prepared = prepare(std::move(operation));
        if (!prepared.prepared || !prepared.prepared->input) {
            std::cerr << "typed preparation: catalogue="
                      << static_cast<int>(prepared.admission.code)
                      << " storage=" << static_cast<int>(prepared.admission.storage.code)
                      << " policy=" << static_cast<int>(prepared.admission.result.decision.code);
            if (prepared.prepared)
                std::cerr << " budget="
                          << static_cast<int>(prepared.prepared->budget.count.plan.measured.code)
                          << " " << prepared.prepared->budget.count.plan.measured.diagnostic;
            if (prepared.failure)
                std::cerr << " failure=" << static_cast<int>(prepared.failure->kind) << " "
                          << prepared.failure->diagnostic;
            std::cerr << "\n";
        }
        check(prepared.admission.code == m::HostCatalogCode::ok && prepared.admission.storage &&
              prepared.admission.result.decision.code == m::policy::Code::ok && prepared.prepared &&
              prepared.prepared->input);
        check(prepared.prepared->budget.count.plan.measured &&
              prepared.prepared->budget.count.plan.policy.count == m::budget::CountAction::local);
        auto prepared_value = std::move(*prepared.prepared->input);
        // An opening missing the measured native active pin is refused before
        // it can reach the provider; carry the exact owner-issued input.
        auto wrong = generate({{prepared_value,
                                {0, "[]", {}},
                                m::MountRequest(mount(argv[2], argv[3])),
                                {},
                                3000,
                                stream},
                               "wrong-input",
                               stream});
        auto* failure = std::get_if<m::Failure>(&wrong);
        check(failure && failure->extent == m::Extent::not_submitted);
        m::CountProjection projection{0, "[]", {}};
        projection.active_input = prepared_value.active_input;
        auto opening = generate({{prepared_value,
                                  projection,
                                  m::MountRequest(mount(argv[2], argv[3])),
                                  {},
                                  3000,
                                  stream},
                                 "typed-response",
                                 stream});
        check(std::holds_alternative<m::HostOpened>(opening));
        auto id = std::get<m::HostOpened>(opening).id;
        ir::Json final;
        if (async) {
            std::string text;
            for (unsigned i = 0; i < 1000; ++i) {
                auto value = consumer.call<m::Observed>(m::AsyncObserve{id, stream}).raw().value;
                if (auto* complete = std::get_if<m::Completed>(&value)) {
                    auto encoded = ir::encode_response(&*complete->response.get());
                    check(std::holds_alternative<ir::Json>(encoded));
                    final = std::get<ir::Json>(std::move(encoded));
                    check(std::holds_alternative<m::Joined>(
                        consumer.call<m::CloseResult>(m::AsyncClose{id})));
                    check(std::holds_alternative<m::Failure>(
                        consumer.call<m::CloseResult>(m::AsyncAccept{id})));
                    break;
                }
                if (auto* delta = std::get_if<m::TextDelta>(&value))
                    text += delta->text;
                else
                    check(std::holds_alternative<m::Activity>(value));
            }
            if (stream)
                check(text == "native typed answer");
            auto cancelled_opening = generate({{std::move(prepared_value),
                                                std::move(projection),
                                                m::MountRequest(mount(argv[2], argv[3])),
                                                {},
                                                3000,
                                                stream},
                                               "cancelled-response",
                                               stream});
            check(std::holds_alternative<m::HostOpened>(cancelled_opening));
            auto cancelled = std::get<m::HostOpened>(cancelled_opening).id;
            check(std::holds_alternative<m::CancelSignalled>(
                consumer.call<m::CancelResult>(m::AsyncCancel{cancelled})));
            check(std::holds_alternative<m::Cancelled>(
                consumer.call<m::Observed>(m::AsyncObserve{cancelled, stream}).raw().value));
            check(std::holds_alternative<m::Joined>(
                consumer.call<m::CloseResult>(m::AsyncClose{cancelled})));
            // The registry may be joined, but an unread exact operation receipt
            // still prevents successful native shutdown.
            auto pending = host.begin_native_async(std::move(stale));
            check(bool(pending.status));
            check(host.shutdown().status.code == m::RegistryCode::bound_with_work);
            auto receipt = std::get<m::HostCataloguePrepared>(consumer.receive(pending));
            check(receipt.admission.code == m::HostCatalogCode::stale);
        } else
            final = finish(host, id);
        check(final.is_object() && final.at("finish_reason") == "stop" &&
              final.at("message").at("message_id") == "typed-response");
        check(bool(host.shutdown()));
        std::cout << final.dump() << '\n';
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--anchor-book") {
        namespace a = m::anchor;
        auto batch = [](std::string id) {
            auto sealed = ir::NativeValues::seal_messages(
                {ir::Message{ir::Role::user, {ir::Text{"fixture"}}, std::move(id)}});
            check(std::holds_alternative<ir::MessageBatch>(sealed));
            return std::get<ir::MessageBatch>(std::move(sealed));
        };
        auto left = ir::NativeValues::seal_left({"fixture", "cut", 1, 1}, batch("L"));
        check(std::holds_alternative<ir::FrozenLeftRef>(left));
        auto request =
            ir::NativeValues::seal_request({batch("R"),
                                            {},
                                            ir::Policy{128},
                                            "offline",
                                            "pal:resident",
                                            "",
                                            std::get<ir::FrozenLeftRef>(std::move(left))});
        check(std::holds_alternative<ir::RequestRef>(request));
        auto source = std::get<ir::RequestRef>(std::move(request));
        auto candidate = [&](std::string continuity, bool transient = false) {
            return a::Candidate{"endpoint",
                                "turn",
                                source,
                                {transient, {{"continuity_id", std::move(continuity)}}}};
        };
        m::GenerationEvidence evidence;
        evidence.markers.emplace(m::CacheMarkerEvidence{
            m::CacheMarkerMode::explicit_tail, false, 52, "cache", 100, 100, false, {}});
        m::CacheMarkerPoint point{m::CacheMarkerLabel::anchor_fixed,
                                  m::CacheMarkerLane::output,
                                  0,
                                  0,
                                  0,
                                  true,
                                  "L",
                                  "fingerprint",
                                  100,
                                  "message"};
        evidence.markers->points.push_back(point);
        a::Book book;
        auto read = [&](bool confirmed = false, a::Tick at = 101) {
            return book.select({"pal:resident", "endpoint", confirmed}, at);
        };
        auto first = book.prepared(1, candidate("first"), &evidence, 100);
        check(bool(first));
        auto selected = read();
        auto* material = std::get_if<a::Selection>(&selected);
        check(material && material->prefix->count == 1 && material->message_id == "L" &&
              material->compact_scope_safe && !material->read_confirmed);
        book.observe(*first, {100, true}, 101); // own write cannot confirm
        check(std::holds_alternative<std::monostate>(read(true)));
        check(!book.prepared(2, candidate("side", true), &evidence, 102));
        auto later = book.prepared(3, candidate("later"), &evidence, 103);
        check(bool(later) && !book.prepared(2, candidate("stale"), &evidence, 104));
        book.observe(*later, {100, false}, 105); // missing provider field is not a read
        check(std::holds_alternative<std::monostate>(read(true, 106)));
        later = book.prepared(4, candidate("later"), &evidence, 107);
        book.observe(*later, {100, true}, 108);
        selected = read(true, 109);
        material = std::get_if<a::Selection>(&selected);
        check(material && material->read_confirmed &&
              material->shell.find("first") != std::string::npos);
        book.renew(3, 1000000); // stale stream cannot renew
        check(std::holds_alternative<std::monostate>(read(false, 1800101)));
        later = book.prepared(5, candidate("new"), &evidence, 1800102);
        check(bool(later));
        book.renew(5, 2000000);
        check(std::holds_alternative<a::Selection>(read(false, 3800000)));
        book.erase_endpoint("endpoint");
        check(std::holds_alternative<std::monostate>(read(false, 3800000)));
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--delay") {
        {
            m::ModelHostPort host(2);
            check(bool(host.status()));
            auto pending = host.begin_delay({40000});
            auto elapsed = host.begin_delay({1});
            check(bool(pending.status) && bool(elapsed.status) &&
                  pending.id.value != elapsed.id.value);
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

    if (argc == 3 && std::string_view(argv[1]) == "--paid-capability") {
        m::ModelHostPort host(2);
        check(bool(host.status()));
        auto observe = [&](std::string provider, std::string model, std::string shape,
                           std::string url, ir::Json cache, bool secrets, bool expected,
                           std::string option) {
            m::BindingPolicyQuery query{std::move(provider),
                                        std::move(model),
                                        std::move(shape),
                                        std::move(url),
                                        {{"prompt_cache", std::move(cache)}}};
            query.credential_ref = "FIXTURE_NOT_A_SECRET";
            query.context_window = 100000;
            query.strict_endpoint = true;
            query.cold = m::ColdBindingRequest{"fixture-origin", {"low", "high"}, false, secrets};
            auto result = host.binding_policy({argv[2], std::move(query)});
            check(bool(result) && result.value.valid && result.value.cold.has_value());
            auto const& cold = *result.value.cold;
            check(cold.paid_carrier_capture == expected);
            check(cold.cache_turn_plan == (expected || option == "anthropic_keepalive"));
            check(cold.mount_options.value(option, false) == expected);
        };
        ir::Json tariff = {
            {"read", .05}, {"write", 1.25}, {"output", 5.}, {"price", 2.}, {"output_limit", 16u}};
        auto response = [&](ir::Json cache, bool secrets, bool expected,
                            std::string url = "https://api.openai.com/v1") {
            cache["paid_terms"]["30m"] = tariff;
            observe("openai", "gpt-6.2-sol", "openai_response", std::move(url), std::move(cache),
                    secrets, expected, "response_keepalive");
        };
        response({{"mode", "explicit"}}, true, true);
        response({{"mode", "explicit"}}, false, false);
        response({{"mode", "implicit"}}, true, false);
        response({{"mode", "hybrid"}}, true, false);
        response({{"enabled", false}}, true, false);
        response({{"mode", "explicit"}}, true, false, "https://fixture.invalid/v1");
        observe("anthropic", "claude-opus-5-5", "anthropic_messages", "https://api.anthropic.com",
                {{"mode", "explicit"}, {"paid_terms", {{"1h", tariff}}}}, true, true,
                "anthropic_keepalive");
        observe("anthropic", "claude-sonnet-5-5", "anthropic_messages", "https://api.anthropic.com",
                {{"mode", "explicit"}}, true, false, "anthropic_keepalive");
        check(bool(host.shutdown()));
        std::cout << "paid carrier capability passed\n";
        return 0;
    }

    if (argc == 4 && std::string_view(argv[1]) == "--cache-profile") {
        m::ModelHostPort host(4);
        check(bool(host.status()));
        m::CacheLifetimeQuery query{
            "openai",      "gpt-6.2-sol", "openai_response", "https://api.openai.com/v1",
            "api_key_ref", "http",        {"30m"},           {},
            false};
        query.paid_terms.push_back({.05, 1.25, 5., 2., 1800, 16});
        auto original = host.cache_lifetime({argv[2], query});
        auto replacement = host.cache_lifetime({argv[3], query});
        check(bool(original) && original.value.ttl == 1800 && original.value.paid &&
              original.value.paid->read == .05);
        check(bool(replacement) && replacement.value.ttl == 77 && replacement.value.paid &&
              replacement.value.paid->read == .125);
        m::BindingPolicyQuery binding{"openai",
                                      "gpt-6.2-sol",
                                      "openai_response",
                                      "https://api.openai.com/v1",
                                      {{"prompt_cache", {{"mode", "explicit"}}}},
                                      1024,
                                      1024};
        auto original_policy = host.binding_policy({argv[2], binding});
        auto replacement_policy = host.binding_policy({argv[3], std::move(binding)});
        check(bool(original_policy) && original_policy.value.valid &&
              original_policy.value.mode == "explicit" && original_policy.value.marker &&
              original_policy.value.marker->limit == 52 &&
              original_policy.value.route.compact == "openai_responses" &&
              original_policy.value.route.standard_input == 272000);
        check(bool(replacement_policy) && replacement_policy.value.valid &&
              replacement_policy.value.mode == "disabled" && !replacement_policy.value.marker &&
              replacement_policy.value.route.physical_window == 777000 &&
              replacement_policy.value.route.standard_input == 1000);
        check(bool(host.shutdown()));
        return 0;
    }
    if (argc == 5 && std::string_view(argv[1]) == "--retry") {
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
        for (unsigned i = 0; i < 100; ++i) {
            auto admitted = host.begin_presentation_poll(opened.id);
            if (mode == "cancel" && rejected)
                check(std::holds_alternative<m::CancelSignalled>(host.cancel(opened.id)));
            auto value = take(admitted);
            if (auto* notice = std::get_if<std::unique_ptr<m::AttemptNotice>>(&value)) {
                if (auto* failure = std::get_if<m::AttemptRejected>(notice->get())) {
                    ++rejected;
                    check(failure->failure.http_status == 429 && failure->response_id == "retry" &&
                          failure->index == 0 && failure->delay_ms == 500);
                    // Replacement publishes a different URL, but the logical attempt
                    // retains its original immutable service generation and IR.
                    check(bool(
                        host.mount(mount(argv[2], std::string(argv[3]) + "/wrong/v1")).status));
                } else {
                    auto& retry = std::get<m::AttemptOpened>(**notice);
                    ++retried;
                    check(retry.index == 1 && retry.response_id == "retry-retry-1" &&
                          retry.wire_bytes > 0);
                }
                continue;
            }
            auto raw = std::move(value).raw().value;
            if (auto* terminal = std::get_if<m::Completed>(&raw)) {
                complete = true;
                check(terminal->response->message.message_id == "retry-retry-1");
                break;
            }
            if (std::holds_alternative<m::Cancelled>(raw)) {
                cancelled = true;
                break;
            }
            if (auto* failure = std::get_if<m::Failure>(&raw)) {
                std::cerr << "terminal failure=" << failure->diagnostic
                          << " extent=" << static_cast<int>(failure->extent) << "\n";
                failed = true;
                break;
            }
        }
        if (mode == "cancel")
            check(rejected == 1 && !retried && cancelled && !complete && !failed);
        else if (mode == "accepted-failure")
            check(!rejected && !retried && failed && !complete && !cancelled);
        else
            check(rejected == 1 && retried == 1 && complete && !cancelled && !failed);
        check(bool(host.close_poll(opened.id)));
        check(std::holds_alternative<m::Joined>(host.close(opened.id)));
        check(bool(host.shutdown()));
        return 0;
    }
    if (argc == 4 && std::string_view(argv[1]) == "--marker-carrier") {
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
        for (unsigned i = 0; i < 100; ++i) {
            auto value = host.next(id).value;
            if (std::holds_alternative<m::Completed>(value)) {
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
        for (unsigned i = 0; i < 100; ++i) {
            auto value = host.next(heartbeat).value;
            if (auto* done = std::get_if<m::KeepaliveCompleted>(&value)) {
                check(done->evidence.usage && done->evidence.usage->cached_input_tokens == 40000);
                complete = true;
                break;
            }
            check(std::holds_alternative<m::Activity>(value));
        }
        check(complete && std::holds_alternative<m::Joined>(host.close(heartbeat)));
        check(std::holds_alternative<m::Joined>(host.drop_keepalive({{token}})));
        check(std::holds_alternative<m::Failure>(
            host.prepare_keepalive({{token}, "endpoint", 3000, false})));
        check(bool(host.shutdown()));
        return 0;
    }
    if (argc == 4 && std::string_view(argv[1]) == "--initial-budget") {
        std::string request(std::istreambuf_iterator<char>(std::cin), {});
        m::ModelHostPort host(4);
        check(bool(host.status()));
        auto config = mount(argv[2], argv[3]);
        config.shape = "openai_response";
        config.options = R"({"count_input":true})";
        check(bool(host.mount(std::move(config)).status));
        for (bool required : {false, true}) {
            m::budget::CountTerms terms{1000, 100, 0, 20, 10, 5, false, required};
            auto opening = host.prepare_budget_count(
                {{{"endpoint", request, 3000}, m::AuxKind::count}, terms});
            check(std::holds_alternative<m::HostOpened>(opening));
            auto id = std::get<m::HostOpened>(opening).id;
            bool terminal = false;
            for (unsigned i = 0; i < 100; ++i) {
                auto value = host.next_observed(id);
                if (required) {
                    auto* raw = std::get_if<m::HostObservation>(&value);
                    check(raw != nullptr);
                    if (auto* failed = std::get_if<m::Failure>(&raw->value)) {
                        check(failed->http_status == 503 && failed->extent == m::Extent::submitted);
                        terminal = true;
                        break;
                    }
                } else if (auto* settled = std::get_if<m::budget::CountSettlement>(&value)) {
                    check(settled->input_tokens == 45 && settled->target == 100 &&
                          !settled->premium && !settled->estimate_high && settled->count_failure &&
                          settled->count_failure->http_status == 503);
                    auto raw = std::move(value).raw();
                    check(std::holds_alternative<m::Failure>(
                        raw.value)); // raw count must not invent provider evidence.
                    terminal = true;
                    break;
                }
                auto* raw = std::get_if<m::HostObservation>(&value);
                check(raw && std::holds_alternative<m::Activity>(raw->value));
            }
            check(terminal && std::holds_alternative<m::Joined>(host.close(id)));
        }
        constexpr auto largest = std::numeric_limits<m::budget::Tokens>::max();
        auto wide =
            m::settle_budget_count({{largest, 1, 0, largest, largest, largest, false, false}, {}});
        check(wide.code == m::budget::Code::ok && wide.estimate_high == 4 &&
              wide.estimate == largest - 4);
        check(bool(host.shutdown()));
        return 0;
    }
    if (argc == 4 && std::string_view(argv[1]) == "--recovery") {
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
            for (unsigned i = 0; i < 1000; ++i) {
                auto value = host.next(id);
                if (std::holds_alternative<m::Completed>(value.value))
                    return value;
                check(std::holds_alternative<m::Activity>(value.value));
            }
            std::abort();
        };
        auto first = terminal(initial);
        auto root = std::get<m::Completed>(first.value).response;
        auto binding = std::move(first.recovery);
        check(binding && root->finish_reason == ir::Finish::length);
        auto sanitize = [&] {
            return host.recover_transform(
                {"endpoint", {m::RecoveryOperation::sanitize, {{root, {"first"}}}, {}}, binding});
        };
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
        m::HostRecoveryGenerate continuation{m::RecoveryPermit{binding, 3, 1, 256, sanitized},
                                             "second", 3000, false, false};
        auto next_open = host.generate_recovery(std::move(continuation));
        check(std::holds_alternative<m::HostOpened>(next_open));
        auto next = std::get<m::HostOpened>(next_open).id;
        auto second = terminal(next);
        auto final = std::get<m::Completed>(second.value).response;
        check(final->finish_reason == ir::Finish::stop);
        auto merge = [&] {
            return host.recover_transform(
                {"endpoint",
                 {m::RecoveryOperation::merge, {{sanitized, {"first"}}, {final, {"second"}}}, {}},
                 binding});
        };
        check(std::holds_alternative<m::Failure>(std::get<m::HostObservation>(merge()).value));
        check(std::holds_alternative<m::Joined>(host.close(next)));
        auto combined = merge();
        check(std::holds_alternative<m::HostObservation>(combined));
        auto merged = std::get<m::Completed>(std::get<m::HostObservation>(combined).value).response;
        check(merged->provider_response_count == 2 && merged->attempt_ids.size() == 2);
        binding = {};
        auto replacement = opened(host, candidate.dump(), "replacement");
        check(finish(host, replacement).at("finish_reason") == "stop");
        check(bool(host.shutdown()));
        return 0;
    }
    if (argc == 7 && std::string_view(argv[1]) == "--api-key") {
        std::string request(std::istreambuf_iterator<char>(std::cin), {});
        m::ModelHostPort host(8);
        check(bool(host.status()));
        check(
            std::holds_alternative<m::Joined>(host.configure_secrets({argv[4], argv[5], argv[6]})));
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
        check(host.mount(mount(argv[2], std::string(argv[3]) + "/wrong/v1")).status.code ==
              m::RegistryCode::abi_mismatch);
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
        check(bool(host.status()) &&
              bool(host.mount(mount(argv[1], std::string(argv[3]) + "/abandoned/v1")).status));
        (void)opened(host, request, "abandoned");
    }
    std::cout << result.dump();
}
