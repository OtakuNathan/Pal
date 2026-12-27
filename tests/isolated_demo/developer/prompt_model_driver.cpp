#include "../../../src/bootstrap/memory_checkpoint.hpp"
#include "../../../src/persistence/runtime_key.hpp"
#include "../../../src/execution/owner_cell.hpp"
#include "../../../src/prompt/model_projection.hpp"
#include "../../../src/prompt/switch_projection.hpp"
#include "../../../src/prompt/transient_projection.hpp"
#include "../../../src/prompt/epoch.hpp"
#include "../../../src/prompt/core_guidance.hpp"
#include "pal_native/model_host_port.hpp"
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <source_location>
#include <uv.h>

namespace b = pal::native_v1::bootstrap;
namespace h = pal::native_v1::history;
namespace p = pal::native_v1::persistence;
namespace ir = pal::native_v1::ir;
namespace m = pal::native_v1::model;
namespace pr = pal::native_v1::prompt;
namespace e = pal::native_v1::execution;
void check(bool ok, std::source_location where = std::source_location::current()) {
    if (!ok) {
        std::cerr << "prompt/model composition failed at " << where.line() << '\n';
        std::abort();
    }
}
template <class T, class V> T take(V value) {
    check(std::holds_alternative<T>(value));
    return std::get<T>(std::move(value));
}
// Private fixture consumer. The owner calls actual FF producer lanes and
// takes each receipt on libuv readiness, without Python or synchronous model
// waits. No tools are exposed and no response can cause another operation.
class WakeConsumer {
    uv_loop_t loop_{};
    struct Waiter {
        std::function<bool()> take;
    };

  public:
    WakeConsumer() {
        check(uv_loop_init(&loop_) == 0);
    }
    ~WakeConsumer() {
        check(uv_loop_close(&loop_) == 0);
    }
    void wait(int fd, std::function<bool()> take_receipt) {
        check(fd >= 0);
        uv_poll_t watch{};
        Waiter waiter{std::move(take_receipt)};
        check(uv_poll_init(&loop_, &watch, fd) == 0);
        watch.data = &waiter;
        check(uv_poll_start(&watch, UV_READABLE, [](uv_poll_t* handle, int status, int) {
                  check(status == 0);
                  if (!static_cast<Waiter*>(handle->data)->take())
                      return;
                  check(uv_poll_stop(handle) == 0);
                  uv_close(reinterpret_cast<uv_handle_t*>(handle), nullptr);
              }) == 0);
        uv_run(&loop_, UV_RUN_DEFAULT);
    }
    template <class Result, class Arg> Result call(m::ModelHostPort& host, Arg argument) {
        auto opening = host.begin_native_async(m::ModelAsyncInput(std::move(argument)));
        check(bool(opening.status));
        std::optional<Result> result;
        wait(opening.fd, [&] {
            auto got = host.take_native_async(opening.ticket);
            check(bool(got.status));
            if (!got.value)
                return false;
            result.emplace(take<Result>(std::move(*got.value)));
            return true;
        });
        check(result.has_value());
        check(host.take_native_async(opening.ticket).status.code == m::PollCode::stale);
        return std::move(*result);
    }
    b::ColdRestoreResult restore(b::MemoryCheckpoint& owner) {
        auto opening = owner.begin_restore();
        check(opening.code == b::MemoryCheckpointCode::ok);
        std::optional<b::ColdRestoreResult> result;
        wait(opening.fd, [&] {
            auto got = owner.take_restore(opening.ticket);
            if (!got.ready)
                return false;
            check(got.transport.ok() && got.recovery);
            result = std::move(got.recovery);
            return true;
        });
        check(bool(result));
        return std::move(*result);
    }
    void save(b::MemoryCheckpoint& owner, e::OwnerCell<b::ColdMemory>& memory,
              std::uint64_t sequence) {
        auto opening = memory.write(
            [&](b::ColdMemory& state) { return owner.begin_save(&state, "resident_checkpoint"); });
        check(opening.code == b::MemoryCheckpointCode::ok);
        wait(opening.fd, [&] {
            auto got = owner.take_save(opening.ticket);
            if (!got.ready)
                return false;
            check(got.transport.ok() && got.reply.failure.ok() && got.reply.sequence == sequence);
            return true;
        });
    }
};
b::ColdRestoreInput descriptors() {
    return {{"pal:resident", {{"memory", "6", {"6"}, 100}}, p::manifest::Mode::compile, {}, {}},
            {"openai_completion"},
            ""};
}
b::ColdMemory fresh() {
    b::ColdMemory state;
    state.records = std::make_unique<h::TurnTable>();
    state.metadata = std::make_unique<p::memory_metadata::Owner>();
    state.cut =
        std::make_unique<h::CutAuthority>(h::OwnerStamp{"private-incarnation", "empty-cut"});
    return state;
}
m::MountInput mount(std::string image, std::string url) {
    auto root = std::filesystem::path(image).parent_path();
    return {std::move(image),
            "endpoint",
            "offline",
            std::move(url),
            "openai_completion",
            "scope",
            "{}",
            "",
            {},
            true,
            (root / "pal_model_default_assembly.so").string(),
            (root / "pal_model_common_strategies.so").string()};
}
const std::string digest(64, 'a');
std::uint64_t configure(m::ModelHostPort& host) {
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
    auto catalogue = host.configure_catalog({0, {std::move(endpoint)}});
    check(catalogue.code == m::HostCatalogCode::ok);
    return catalogue.generation;
}
std::vector<pr::EpochContribution> contributions(bool cold, std::string persona = "private persona",
                                                 std::string guidance = "private guidance") {
    auto body = [&](std::string text) -> std::optional<std::string> {
        return cold ? std::optional<std::string>{std::move(text)} : std::nullopt;
    };
    return {
        {{"identity", "system", "", "", 0, 0, true, false, false},
         {"private.identity", "", false, false},
         body("private fixed prompt"),
         {}},
        {{"persona", "developer", "", "", 0, 0, true, false, false},
         {"private.persona", "", false, false},
         body(std::move(persona)),
         {}},
        {{"operating_guidance", "developer", "", "", 0, 0, true, false, false},
         {"private.guidance", "", false, false},
         std::move(guidance),
         {}},
    };
}
pr::EpochPrepared prepare_prompt(b::ColdMemory& state, std::string id, h::TableNumber token,
                                 pr::EpochObservation observed,
                                 std::vector<pr::EpochContribution> sources,
                                 pr::RuntimePlacement runtime = pr::RuntimePlacement::history) {
    auto result = pr::prepare_epoch(&*state.records, &*state.cut,
                                    {std::move(observed), std::move(id), "private-continuity",
                                     token, std::move(sources), runtime},
                                    false);
    if (auto* failure = std::get_if<pr::EpochFailure>(&result))
        std::cerr << "prompt epoch refusal " << static_cast<int>(failure->code) << " "
                  << failure->history.diagnostic << " at " << failure->ordinal << '\n';
    return take<pr::EpochPrepared>(std::move(result));
}
h::TableNumber publish_prompt(b::ColdMemory& state, pr::EpochPrepared value) {
    check(!pr::validate_epoch(&*state.records, &*state.cut, value.observed, value.turn,
                              value.active));
    if (value.mutation.changed)
        check(bool(state.records->publish(value.mutation.ticket)));
    return value.mutation.token;
}
pr::ModelPreparationInput request(std::string id, h::TableNumber token, std::uint64_t generation) {
    m::HostGenerationPolicyQuery query{"endpoint",
                                       digest,
                                       generation,
                                       {64,
                                        {},
                                        {},
                                        {},
                                        ir::ThinkingSelection::lowest_supported,
                                        {m::policy::Configured::selected, {}}},
                                       {},
                                       false,
                                       ""};
    ir::Policy policy;
    policy.tool_choice = "none";
    return {{"", std::move(id), token},
            std::move(query),
            {std::move(policy), "offline", "pal:resident", "", ""},
            {0, 0, 0, 16, 0, 0, false, false, false, true}};
}
pr::ModelProjection capture(e::OwnerCell<b::ColdMemory>& memory, std::string id,
                            h::TableNumber token, std::uint64_t generation) {
    return take<pr::ModelProjection>(memory.write([&](b::ColdMemory& state) {
        return pr::ModelProjection::capture(&*state.records, &*state.cut,
                                            request(id, token, generation));
    }));
}
void turn(WakeConsumer& consumer, m::ModelHostPort& host, e::OwnerCell<b::ColdMemory>& memory,
          m::MountInput config, std::string id, std::string question, bool stream, bool interject) {
    auto gen = configure(host);
    auto token = memory.write([&](b::ColdMemory& state) {
        auto opening = state.records->prepare_opening(
            id,
            {"{}", h::IngressText{id + "-user", std::move(question), "{}", "user_request"},
             "2026-12-07T00:00:00+00:00", std::string{}},
            false);
        check(opening.changed && bool(opening.outcome) &&
              bool(state.records->publish(opening.ticket)));
        auto observed = take<pr::EpochObservation>(pr::observe_epoch(&*state.records, &*state.cut));
        check(observed.cold() == interject); // the authenticated restart already owns the epoch
        auto prepared =
            prepare_prompt(state, id, opening.token, observed, contributions(observed.cold()));
        check(prepared.mutation.changed);
        return publish_prompt(state, std::move(prepared));
    });
    auto projected = capture(memory, id, token, gen);
    check(!projected.reused_settled());
    auto warm = capture(memory, id, token, gen);
    h::TurnTable foreign;
    check(memory.write([&](b::ColdMemory& state) { return warm.current(&foreign, &*state.cut); })
              .code == h::TableCode::stale);
    const auto warm_prior = projected.layout();
    check(warm.reused_settled() && warm.layout().leading.same_seals(&warm_prior.leading) &&
          warm.layout().active_input == projected.layout().active_input);
    // Selecting a different history view supersedes the projection even
    // when this active record and its semantic messages are unchanged.
    memory.write([](b::ColdMemory& state) {
        auto another = state.records->select_history("different-input");
        check(bool(another.outcome));
        return true;
    });
    check(memory
              .write([&](b::ColdMemory& state) {
                  return projected.current(&*state.records, &*state.cut);
              })
              .code == h::TableCode::stale);
    projected = capture(memory, id, token, gen);
    check(!projected.reused_settled());
    auto prepared = consumer.call<m::HostCataloguePrepared>(host, projected.preparation());
    check(prepared.admission.code == m::HostCatalogCode::ok && prepared.prepared &&
          prepared.prepared->input && prepared.prepared->budget.count.plan.measured &&
          prepared.prepared->budget.count.plan.policy.count == m::budget::CountAction::local);
    // Explicit user clarification changes R while the prepared request has
    // not been submitted. The old owner observation must no longer be used.
    if (interject) {
        token = memory.write([&](b::ColdMemory& state) {
            ir::Message next{
                ir::Role::user, {ir::Text{"private clarification"}}, id + "-clarification"};
            auto value = take<ir::Json>(ir::encode_message(&next)).dump();
            auto appended = state.records->prepare_context(
                id, {h::ContextAppendKind::user, {{std::move(value)}}, {}, "", "null", ""}, false);
            check(appended.changed && bool(appended.outcome) &&
                  bool(state.records->publish(appended.ticket)));
            return appended.token;
        });
        check(memory
                  .write([&](b::ColdMemory& state) {
                      return projected.current(&*state.records, &*state.cut);
                  })
                  .code == h::TableCode::stale);
        auto not_opened = memory.write([&](b::ColdMemory& state) {
            return projected.bind(&*state.records, &*state.cut, std::move(prepared),
                                  m::MountRequest(config), 3000, stream);
        });
        check(std::get<h::TableOutcome>(not_opened).code == h::TableCode::stale);
        auto revised = capture(memory, id, token, gen);
        const auto revised_prior = projected.layout();
        check(revised.reused_settled() &&
              revised.layout().leading.same_seals(&revised_prior.leading) &&
              revised.layout().active_input != projected.layout().active_input);
        projected = std::move(revised);
        prepared = consumer.call<m::HostCataloguePrepared>(host, projected.preparation());
        check(prepared.prepared && prepared.prepared->input);
    }
    auto stale_catalogue = prepared;
    stale_catalogue.admission.code = m::HostCatalogCode::stale;
    auto model_refusal = memory.write([&](b::ColdMemory& state) {
        return projected.bind(&*state.records, &*state.cut, std::move(stale_catalogue),
                              m::MountRequest(config), 3000, stream);
    });
    check(std::get<m::HostCataloguePrepared>(model_refusal).admission.code ==
          m::HostCatalogCode::stale);
    // The model receipt's exact active pin cannot be replaced by another
    // measurement, even if its catalogue and output policy are equal.
    auto unrelated = prepared;
    unrelated.prepared->input->active_input = {};
    auto refused = memory.write([&](b::ColdMemory& state) {
        return projected.bind(&*state.records, &*state.cut, std::move(unrelated),
                              m::MountRequest(config), 3000, stream);
    });
    check(std::get<m::Failure>(refused).extent == m::Extent::not_submitted);
    auto binding = memory.write([&](b::ColdMemory& state) {
        return projected.bind(&*state.records, &*state.cut, std::move(prepared),
                              m::MountRequest(std::move(config)), 3000, stream);
    });
    auto result = consumer.call<m::HostGenerateResult>(
        host, m::RetainedGenerate{take<m::GenerateOpening>(std::move(binding)), id + "-assistant",
                                  stream});
    if (auto* failure = std::get_if<m::Failure>(&result))
        std::cerr << failure->diagnostic << '\n';
    auto opened = take<m::HostOpened>(std::move(result));
    ir::ResponseRef answer;
    std::string text;
    for (unsigned i = 0; i < 1000; ++i) {
        auto value =
            consumer.call<m::Observed>(host, m::AsyncObserve{opened.id, stream}).raw().value;
        if (auto* complete = std::get_if<m::Completed>(&value)) {
            answer = std::move(complete->response);
            break;
        }
        if (auto* delta = std::get_if<m::TextDelta>(&value))
            text += delta->text;
        else {
            if (auto* failure = std::get_if<m::Failure>(&value))
                std::cerr << failure->diagnostic << '\n';
            check(std::holds_alternative<m::Activity>(value));
        }
    }
    check(answer && answer->finish_reason == ir::Finish::stop &&
          answer->message.parts.size() == 1 &&
          std::holds_alternative<ir::Text>(answer->message.parts.front()));
    if (stream)
        check(text == std::get<ir::Text>(answer->message.parts.front()).text);
    check(std::holds_alternative<m::Joined>(
        consumer.call<m::CloseResult>(host, m::AsyncClose{opened.id})));
    // Only an actual terminal ordinary-text receipt is published. No tool,
    // continuation, or automatic retry path is part of this fixture.
    memory.write([&](b::ColdMemory& state) {
        check(bool(projected.current(&*state.records, &*state.cut)));
        auto accepted = state.records->stream_response(id, std::move(answer), false,
                                                       "2026-12-07T00:00:01+00:00");
        check(bool(accepted.outcome));
        auto closed =
            state.records->prepare_record_action(id, h::CloseAction{h::CloseKind::settle}, false);
        check(closed.changed && bool(closed.outcome) &&
              bool(state.records->publish(closed.ticket)));
        check(projected.current(&*state.records, &*state.cut).code == h::TableCode::stale);
        return true;
    });
    check(bool(host.shutdown()));
}
void epoch_only() {
    auto state = fresh();
    auto opening = state.records->prepare_opening(
        "epoch-turn",
        {"{}",
         h::IngressText{"epoch-user", "private question", "{}", "user_request"},
         {},
         std::string{}},
        false);
    check(opening.changed && bool(opening.outcome) && bool(state.records->publish(opening.ticket)));
    auto cold = take<pr::EpochObservation>(pr::observe_epoch(&*state.records, &*state.cut));
    check(cold.cold() && cold.epoch == R"(["private-incarnation",0])");
    auto missing = contributions(true);
    missing.front().text.reset();
    auto invalid = pr::prepare_epoch(
        &*state.records, &*state.cut,
        {cold, "epoch-turn", "private-continuity", opening.token, std::move(missing)}, false);
    check(std::get<pr::EpochFailure>(invalid).code == pr::EpochCode::author);
    auto invalid_utf8 = contributions(true);
    invalid_utf8.front().text = std::string(1, static_cast<char>(0xff));
    auto malformed = pr::prepare_epoch(
        &*state.records, &*state.cut,
        {cold, "epoch-turn", "private-continuity", opening.token, std::move(invalid_utf8)}, false);
    check(std::get<pr::EpochFailure>(malformed).code == pr::EpochCode::author);
    auto source_stamp = state.cut->read();
    check(source_stamp.status == h::Status::ok && source_stamp.stamp);
    auto guide = pr::repository_work_contribution(true);
    check(guide.text && guide.lifetime == pr::ContributionLifetime::fixed_epoch);
    auto guide_body = *guide.text;
    auto guided = take<ir::MessageBatch>(pr::prepare_fixed_epoch(cold.epoch, {guide}));
    check(guided->size() == 1 && guided->front().role == ir::Role::developer &&
          guided->front().prompt_region == ir::Region::stable_system);
    check(std::get<ir::Text>(guided->front().parts.front()).text.find(guide_body) !=
          std::string::npos);
    auto successor_guided = take<h::FixedPreambleCommit>(
        pr::prepare_fixed_successor(*source_stamp.stamp, {std::move(guide)}));
    check(successor_guided.messages->size() == 1 && successor_guided.sources.empty() &&
          !pr::repository_work_contribution(false).text);
    auto invalid_guide = pr::repository_work_contribution(true);
    invalid_guide.fragment.target = "user_context";
    check(take<pr::EpochFailure>(pr::prepare_fixed_epoch(cold.epoch, {std::move(invalid_guide)}))
              .code == pr::EpochCode::author);
    auto initial_baseline = take<h::FixedPreambleCommit>(
        pr::prepare_fixed_successor(*source_stamp.stamp, contributions(true)));
    auto expected_fixed =
        take<ir::MessageBatch>(pr::prepare_fixed_epoch(cold.epoch, contributions(true)));
    auto after1 = take<pr::EpochObservation>(pr::observe_epoch(&*state.records, &*state.cut));
    check(pr::valid_fixed_epoch(&expected_fixed) && cold.same(&after1));
    auto invalid_fixed = contributions(true);
    invalid_fixed.front().text.reset();
    check(std::get<pr::EpochFailure>(pr::prepare_fixed_epoch(cold.epoch, std::move(invalid_fixed)))
              .code == pr::EpochCode::author);
    auto candidate = prepare_prompt(state, "epoch-turn", opening.token, cold, contributions(true));
    auto after2 = take<pr::EpochObservation>(pr::observe_epoch(&*state.records, &*state.cut));
    check(candidate.mutation.changed && cold.same(&after2));
    check(bool(state.records->abort(candidate.mutation.ticket)));
    auto after3 = take<pr::EpochObservation>(pr::observe_epoch(&*state.records, &*state.cut));
    check(cold.same(&after3));
    auto token = publish_prompt(
        state, prepare_prompt(state, "epoch-turn", opening.token, cold, contributions(true)));
    auto warm = take<pr::EpochObservation>(pr::observe_epoch(&*state.records, &*state.cut));
    check(!warm.cold() && warm.epoch == cold.epoch);
    auto pinned = state.records->preamble_batch(warm.epoch, warm.preamble);
    check(bool(pinned.outcome) && pinned.wire && pinned.wire->size() == 2);
    check(expected_fixed->size() == pinned.wire->size());
    for (std::size_t i = 0; i < expected_fixed->size(); ++i)
        check(take<ir::Json>(ir::encode_message(&((*expected_fixed.get())[i]))) ==
              take<ir::Json>(ir::encode_message(&((*pinned.wire.get())[i]))));
    auto initial_ledger = state.records->frozen_preamble(warm.epoch, {});
    check(bool(initial_ledger.outcome) &&
          h::submission_detail::json_equal(
              &take<ir::Json>(ir::parse_json(initial_ledger.payload))["sources"],
              &initial_baseline.sources));
    auto prior = state.records->model_projection("", "epoch-turn", token);
    check(bool(prior.outcome) && prior.right);
    // A changed persona is not read on the warm epoch; an actual changed
    // dynamic developer contribution becomes R instead.
    auto changed = contributions(false, "persona-edit-not-yet-visible", "changed guidance");
    changed[1].text = "persona-edit-not-yet-visible";
    auto revised = prepare_prompt(state, "epoch-turn", token, warm, std::move(changed));
    check(revised.mutation.changed);
    token = publish_prompt(state, std::move(revised));
    auto current = take<pr::EpochObservation>(pr::observe_epoch(&*state.records, &*state.cut));
    check(current.same(&warm) &&
          state.records->preamble_batch(warm.epoch, warm.preamble).wire == pinned.wire);
    auto after = state.records->model_projection("", "epoch-turn", token);
    check(bool(after.outcome) && after.reused_settled && after.stable.same_seals(&prior.stable) &&
          after.right->count > prior.right->count);
    // Runtime placement is supplied by the strategy, not inferred here.
    auto model_guidance = contributions(false, "", "changed guidance");
    model_guidance.push_back(
        {{"runtime", "runtime_reminder", "", "status", 0, 0, true, false, false},
         {"private.runtime", "status", true, false},
         "private reminder",
         {}});
    auto routed = prepare_prompt(state, "epoch-turn", token, warm, std::move(model_guidance),
                                 pr::RuntimePlacement::model);
    check(
        routed.reminder ==
        "<runtime_reminder priority=\"high\">\n<status>\nprivate reminder\n</status>\n</runtime_reminder>");
    if (routed.mutation.changed)
        token = publish_prompt(state, std::move(routed));
    // A promotion changes only the committed revision; it must not thaw
    // the fixed instructions. The detached cut fixture below exercises just
    // the epoch observation relation, not the physical history transaction.
    auto promoted_from = state.cut->read();
    check(promoted_from.status == h::Status::ok && promoted_from.stamp);
    auto promoted = *promoted_from.stamp;
    promoted.cut_id = "promoted-cut";
    promoted.whole = 1;
    ++promoted.revision;
    auto promotion = state.cut->prepare(h::Change::promote, &*promoted_from.stamp, promoted);
    check(promotion.status == h::Status::ok &&
          state.cut->publish(promotion.ticket).status == h::Status::ok);
    auto after4 = take<pr::EpochObservation>(pr::observe_epoch(&*state.records, &*state.cut));
    check(warm.same(&after4));
    // Exercise the actual generated cut authority in isolation. This is
    // the epoch boundary guard, not a physical compact-install fixture.
    auto staged = prepare_prompt(state, "epoch-turn", token, warm,
                                 contributions(false, "", "third guidance"));
    check(staged.mutation.changed);
    auto old = state.cut->read();
    check(old.status == h::Status::ok && old.stamp);
    auto next_fixed = take<h::FixedPreambleCommit>(pr::prepare_fixed_successor(
        *old.stamp, contributions(true, "new persona", "new guidance")));
    check(bool(h::validate_fixed_preamble_commit(&*old.stamp, &next_fixed)));
    auto next = *old.stamp;
    next.cut_id = "new-cut";
    next.whole = 1;
    ++next.revision;
    ++next.generation;
    check(state.cut->open_run("private-compact", &*old.stamp) == h::Status::ok);
    check(state.cut->ready_run("private-compact", "candidate") == h::Status::ok);
    auto promote =
        state.cut->prepare(h::Change::install, &*old.stamp, next, "private-compact", "candidate");
    check(promote.status == h::Status::ok &&
          state.cut->publish(promote.ticket).status == h::Status::ok);
    auto stale = pr::validate_epoch(&*state.records, &*state.cut, staged.observed, staged.turn,
                                    staged.active);
    check(stale && stale->code == pr::EpochCode::stale &&
          bool(state.records->abort(staged.mutation.ticket)));
    auto rotated = take<pr::EpochObservation>(pr::observe_epoch(&*state.records, &*state.cut));
    check(rotated.cold() && rotated.epoch == R"(["private-incarnation",1])");
    token =
        publish_prompt(state, prepare_prompt(state, "epoch-turn", token, rotated,
                                             contributions(true, "new persona", "new guidance")));
    auto frozen = take<pr::EpochObservation>(pr::observe_epoch(&*state.records, &*state.cut));
    auto refreshed = state.records->preamble_batch(frozen.epoch, frozen.preamble);
    check(!frozen.cold() && bool(refreshed.outcome) && refreshed.wire != pinned.wire &&
          std::get<ir::Text>((*refreshed.wire.get())[1].parts.front()).text.find("new persona") !=
              std::string::npos);
    check(next_fixed.epoch == frozen.epoch &&
          next_fixed.messages->size() == refreshed.wire->size());
    for (std::size_t i = 0; i < next_fixed.messages->size(); ++i)
        check(take<ir::Json>(ir::encode_message(&((*next_fixed.messages.get())[i]))) ==
              take<ir::Json>(ir::encode_message(&((*refreshed.wire.get())[i]))));
    check(bool(state.records->model_projection("", "epoch-turn", token).outcome));
}
// The advice projection is pure data: no model host, request submission,
// provider credentials, channel or execution callbacks.
void switch_continuity_only(bool borrowed = false) {
    for (bool cut_owned : {false, true})
        for (std::string anchor : {"", "user", "missing"}) {
            h::TurnTable table;
            h::CutAuthority cut(
                h::OwnerStamp{"switch-private", "switch-cut", cut_owned ? 1u : 0u, 0, 0, 0});
            auto row = [](std::string id, std::vector<ir::Message> messages,
                          ir::Json metadata = ir::Json::object()) {
                ir::Json parts = ir::Json::array();
                for (auto& m : messages)
                    parts.push_back(take<ir::Json>(ir::encode_message(&m)));
                return ir::Json{{"turn_id", std::move(id)},
                                {"state", "settled"},
                                {"revision", 0},
                                {"metadata", std::move(metadata)},
                                {"messages", std::move(parts)}}
                    .dump();
            };
            auto text = [](std::string id, ir::Role role, std::string body, std::string kind = {}) {
                ir::Message value;
                value.message_id = std::move(id);
                value.role = role;
                value.semantic_kind = std::move(kind);
                value.parts.emplace_back(ir::Text{std::move(body)});
                return value;
            };
            auto seed_row =
                row("summary-turn",
                    {text("seed", ir::Role::assistant, "summary body", "runtime_context_summary")},
                    anchor.empty() ? ir::Json::object() : ir::Json{{"continuity_anchor", anchor}});
            auto next_row =
                row("history-turn", {text("header", ir::Role::developer, "historical instruction"),
                                     text("user", ir::Role::user, "question")});
            for (auto value : {seed_row, next_row}) {
                auto candidate = table.prepare(h::TableChange::append, {{std::move(value)}});
                check(bool(candidate.outcome) && bool(table.publish(candidate.ticket)));
            }
            auto before = table.summary_identity();
            check(bool(before.outcome) && before.value.source_id == "seed");
            auto before_payload = table.read("summary-turn", {before.value.token}).payload;
            auto epoch = take<pr::EpochObservation>(pr::observe_epoch(&table, &cut));
            check(epoch.cold());
            auto fixed =
                take<ir::MessageBatch>(pr::prepare_fixed_epoch(epoch.epoch, contributions(true)));
            auto capture = [&] {
                auto inputs = request("unused", {}, 1);
                return take<m::HostCatalogueSwitchQuery>(pr::capture_switch(
                    &table, &cut,
                    {std::move(inputs.policy), std::move(inputs.surface), inputs.limits, fixed}));
            };
            auto first = capture(), second = capture();
            auto stable = first.history.request.stable;
            check(first.fixed && first.fixed->stable.size() == 1 &&
                  first.fixed->stable[0] == fixed);
            // Only one selected batch is adjusted and subsequent advice reuses its
            // exact seals. The fixed-only baseline stays byte-for-byte identical.
            check(stable.same_seals(&second.history.request.stable));
            std::vector<ir::Message> observed;
            for (std::size_t i = 1; i < stable.size(); ++i)
                for (auto const& m : *stable[i].get())
                    observed.push_back(m);
            const bool inserted = cut_owned || anchor == "missing";
            check(observed.size() == (inserted ? 3u : 2u));
            check(observed[0].message_id == "header");
            if (inserted) {
                check(observed[1].message_id == "continuity:seed" &&
                      observed[2].message_id == "user");
                check(observed[1].role == ir::Role::user && observed[1].parts.size() == 1);
            } else {
                check(observed[1].message_id == "user" && observed[1].parts.size() == 2);
                check(std::get<ir::Text>(observed[1].parts[0]).text ==
                      h::continuity_reference_text("summary body"));
                check(std::get<ir::Text>(observed[1].parts[1]).text == "question");
            }
            auto after = table.summary_identity();
            check(bool(after.outcome) && after.value.token == before.value.token &&
                  after.value.source_id == before.value.source_id);
            check(table.read("summary-turn", {before.value.token}).payload == before_payload);
            if (!borrowed)
                continue;
            auto scoped = text("expired-scope", ir::Role::developer, "only next user");
            scoped.instruction_scope = ir::Scope::next_user_message;
            auto scope_row = row("scope-turn", {std::move(scoped)});
            auto active_row = ir::Json::parse(
                row("main-active", {text("main-private", ir::Role::user, "not borrowed")}), nullptr,
                false);
            active_row["state"] = "active";
            for (auto value : {scope_row, active_row.dump()}) {
                auto candidate = table.prepare(h::TableChange::append, {{std::move(value)}});
                check(bool(candidate.outcome) && bool(table.publish(candidate.ticket)));
            }
            using View = h::TurnTable::ClosedContinuityView;
            auto closed = take<pr::ClosedContinuity>(
                pr::project_closed_continuity(&table, &cut, View::borrowed_ordinary));
            auto current = table.borrow_closed_model_projection();
            check(bool(current.outcome) && current.series.size() == 3);
            check(std::get<h::TableOutcome>(
                      pr::project_closed_continuity(&table, &cut, View::idle_control))
                      .code == h::TableCode::stale);
            auto inputs = request("unused", {}, 1);
            auto side = take<pr::TransientProjection>(pr::TransientProjection::capture(
                &table, &cut, epoch, contributions(true), "side-id", "side question",
                std::move(inputs.policy), std::move(inputs.surface), inputs.limits));
            auto side_input = side.preparation().budget.request;
            std::vector<std::string> ids;
            for (std::size_t i = 1; i < side_input.stable.size(); ++i)
                for (auto const& m : *side_input.stable[i].get())
                    ids.push_back(m.message_id);
            std::vector<std::string> expected =
                inserted ? std::vector<std::string>{"header", "continuity:seed", "user"}
                         : std::vector<std::string>{"header", "user"};
            check(ids == expected && side_input.active_input &&
                  side_input.active_input->count == 1);
            for (auto const& slice : side_input.active_input->slices())
                for (auto const& m : slice.messages())
                    check(m.message_id == "side-id");
            // An active-only publication does not invalidate the borrowed
            // immutable series or let its new body enter the side view.
            active_row["revision"] = 1;
            active_row["messages"][0]["parts"][0]["text"] = "changed main input";
            auto mutation = table.prepare(h::TableChange::replace, {{active_row.dump()}});
            check(bool(mutation.outcome) && bool(table.publish(mutation.ticket)));
            auto repeat = take<pr::ClosedContinuity>(
                pr::project_closed_continuity(&table, &cut, View::borrowed_ordinary));
            check(closed.series == repeat.series && closed.seed == repeat.seed);
            check(table.summary_identity().value.token == before.value.token);
            check(table.read("summary-turn", {before.value.token}).payload == before_payload);
        }
}
// Exact ordinary semantic data projection only. No provider/model host,
// callback or tool invocation is involved.
void ordinary_continuity_only() {
    for (int shape = 0; shape < 4; ++shape) {
        h::TurnTable table;
        h::CutAuthority cut(h::OwnerStamp{"ordinary-private", "ordinary-cut", 1, 0, 0, 0});
        auto text = [](std::string id, ir::Role role, std::string body, std::string kind = {}) {
            ir::Message value;
            value.message_id = std::move(id);
            value.role = role;
            value.semantic_kind = std::move(kind);
            value.parts.emplace_back(ir::Text{std::move(body)});
            return value;
        };
        auto row = [](std::string id, std::string state, std::vector<ir::Message> messages,
                      std::uint64_t revision = 0) {
            ir::Json values = ir::Json::array();
            for (auto& m : messages)
                values.push_back(take<ir::Json>(ir::encode_message(&m)));
            return ir::Json{{"turn_id", std::move(id)},
                            {"state", std::move(state)},
                            {"revision", revision},
                            {"metadata", ir::Json::object()},
                            {"messages", std::move(values)}}
                .dump();
        };
        auto append = [&](std::string value) {
            auto prepared = table.prepare(h::TableChange::append, {{std::move(value)}});
            check(bool(prepared.outcome) && bool(table.publish(prepared.ticket)));
            return prepared.tokens.front();
        };
        append(
            row("summary-turn", "settled",
                {text("seed", ir::Role::assistant, "compact summary", "runtime_context_summary")}));
        if (shape == 0)
            append(row("closed", "settled",
                       {text("header", ir::Role::developer, "old instruction"),
                        text("old", ir::Role::user, "old text")}));
        else if (shape == 1 || shape == 2)
            append(
                row("closed", "settled", {text("header", ir::Role::developer, "old instruction")}));
        std::vector<ir::Message> active;
        if (shape == 1 || shape == 2)
            active.push_back(text("active-header", ir::Role::developer, "current instruction"));
        if (shape == 2)
            active.push_back(text("another-header", ir::Role::developer, "another instruction"));
        if (shape != 2)
            active.push_back(text("active", ir::Role::user, "current question"));
        auto token = h::TableNumber{append(row("active-turn", "active", active))};
        auto capture = [&](h::TableNumber revision) {
            return take<pr::ModelProjection>(
                pr::ModelProjection::capture(&table, &cut, request("active-turn", revision, 1)));
        };
        auto before = capture(token).preparation().budget.request;
        auto again = capture(token).preparation().budget.request;
        check(before.stable.same_seals(&again.stable));
        auto stable_ids = [](ir::StableBatchList value) {
            std::vector<std::string> ids;
            for (std::size_t i = 0; i < value.size(); ++i)
                for (auto const& m : *value[i].get())
                    ids.push_back(m.message_id);
            return ids;
        };
        auto active_ids = [](ir::ActiveInput value) {
            std::vector<std::string> ids;
            for (auto const& slice : value->slices())
                for (auto const& m : slice.messages())
                    ids.emplace_back(m.message_id);
            return ids;
        };
        const std::vector<std::vector<std::string>> stable_expected{
            {"header", "continuity:seed", "old"}, {"header"}, {"header"}, {"continuity:seed"}};
        const std::vector<std::vector<std::string>> active_expected{
            {"active"},
            {"active-header", "continuity:seed", "active"},
            {"active-header", "another-header", "continuity:seed"},
            {"active"}};
        check(stable_ids(before.stable) == stable_expected[shape]);
        check(active_ids(before.active_input) == active_expected[shape]);
        // R grows, while a selected adjusted L remains identical by ownership.
        active.push_back(text("followup", ir::Role::user, "new input"));
        auto changed =
            table.prepare(h::TableChange::replace, {{row("active-turn", "active", active, 1)}});
        check(bool(changed.outcome) && bool(table.publish(changed.ticket)));
        auto fresh = capture({changed.tokens.front()}).preparation().budget.request;
        auto expected = active_expected[shape];
        expected.push_back("followup");
        check(before.stable.same_seals(&fresh.stable) &&
              active_ids(fresh.active_input) == expected);
        // Rejected duplicate is a typed data refusal, not a second summary.
        active.push_back(text("continuity:seed", ir::Role::user, "duplicate"));
        changed =
            table.prepare(h::TableChange::replace, {{row("active-turn", "active", active, 2)}});
        check(bool(changed.outcome) && bool(table.publish(changed.ticket)));
        auto invalid = pr::ModelProjection::capture(
            &table, &cut, request("active-turn", {changed.tokens.front()}, 1));
        check(std::holds_alternative<h::TableOutcome>(invalid) &&
              std::get<h::TableOutcome>(invalid).code == h::TableCode::unsupported);
    }
}
void legacy_model_continuity_only() {
    for (int scenario = 0; scenario < 10; ++scenario) {
        auto mode = scenario % 5;
        bool mixed = scenario >= 5;
        h::TurnTable table;
        h::CutAuthority cut(h::OwnerStamp{"legacy-private", "legacy-cut", 0, 0, 0, 0});
        auto message = [](std::string id, ir::Role role, std::string text, std::string kind = {}) {
            ir::Message m;
            m.message_id = std::move(id);
            m.role = role;
            m.semantic_kind = std::move(kind);
            m.parts.emplace_back(ir::Text{std::move(text)});
            return m;
        };
        auto row = [](std::string id, std::string phase, std::vector<ir::Message> messages,
                      ir::Json metadata = ir::Json::object(), std::uint64_t revision = 0) {
            ir::Json values = ir::Json::array();
            for (auto& m : messages)
                values.push_back(take<ir::Json>(ir::encode_message(&m)));
            return ir::Json{{"turn_id", std::move(id)},
                            {"state", std::move(phase)},
                            {"revision", revision},
                            {"metadata", std::move(metadata)},
                            {"messages", std::move(values)}}
                .dump();
        };
        auto append = [&](std::string value) {
            auto item = table.prepare(h::TableChange::append, {{std::move(value)}});
            check(bool(item.outcome) && bool(table.publish(item.ticket)));
            return h::TableNumber{item.tokens.front()};
        };
        const bool prebound = mode == 2 || mode == 3;
        bool closed_user = mode == 0 || mode == 2;
        const std::string expected_anchor = mode == 0   ? "closed-user"
                                            : mode == 3 ? "missing"
                                            : mode == 4 ? "continuity:seed"
                                                        : "active-user";
        auto seed =
            message("seed", ir::Role::assistant, "legacy summary", "runtime_context_summary");
        std::vector<ir::Message> summary;
        if (mixed)
            summary.push_back(message("seed-header", ir::Role::developer, "retained header"));
        summary.push_back(seed);
        append(
            row("summary", "settled", std::move(summary),
                prebound ? ir::Json{{"continuity_anchor", expected_anchor}} : ir::Json::object()));
        std::vector<ir::Message> closed{message("header", ir::Role::developer, "old header")};
        if (closed_user)
            closed.push_back(message("closed-user", ir::Role::user, "old question"));
        append(row("closed", "settled", std::move(closed)));
        std::vector<ir::Message> active{
            message("active-header", ir::Role::developer, "active header")};
        if (mode != 4)
            active.push_back(message("active-user", ir::Role::user, "current question"));
        auto active_token = append(row("active", "active", active));
        auto before = table.summary_identity().value;
        auto capture = [&](h::TableNumber token) {
            return take<pr::ModelProjection>(
                pr::ModelProjection::capture(&table, &cut, request("active", token, 1)));
        };
        auto first = capture(active_token);
        auto wire = first.preparation().budget.request;
        auto after = table.summary_identity().value;
        check(after.position == (mixed ? 1u : 0u) && after.source_id == "seed" &&
              (prebound ? after.token == before.token : after.token != before.token));
        auto stored = ir::Json::parse(table.read("summary", {after.token}).payload, nullptr, false);
        check(stored["metadata"]["continuity_anchor"] == expected_anchor &&
              stored["revision"] == (prebound ? 0 : 1));
        auto observe = [&](m::budget::Input input) {
            std::vector<std::pair<std::string, std::vector<std::string>>> rows;
            auto collect = [&](auto value) {
                std::vector<std::string> parts;
                for (auto const& part : value.parts)
                    parts.push_back(std::get<ir::Text>(part).text);
                rows.emplace_back(std::string(value.message_id), std::move(parts));
            };
            for (std::size_t i = 0; i < input.stable.size(); ++i)
                for (auto const& value : *input.stable[i].get())
                    collect(value);
            for (auto const& slice : input.active_input->slices())
                for (auto const& value : slice.messages())
                    collect(value);
            return rows;
        };
        auto rows = observe(wire);
        std::vector<std::string> ids;
        for (auto const& r : rows)
            ids.push_back(r.first);
        if (mixed) {
            check(!ids.empty() && ids.front() == "seed-header" &&
                  rows.front().second == std::vector<std::string>{"retained header"});
            ids.erase(ids.begin());
        }
        if (mode == 0)
            check(ids == std::vector<std::string>{"header", "closed-user", "active-header",
                                                  "active-user"});
        else if (mode == 1)
            check(ids == std::vector<std::string>{"header", "active-header", "active-user"});
        else if (mode == 2)
            check(ids == std::vector<std::string>{"header", "closed-user", "active-header",
                                                  "active-user"});
        else if (mode == 3)
            check(ids == std::vector<std::string>{"header", "active-header", "continuity:seed",
                                                  "active-user"});
        else
            check(ids == std::vector<std::string>{"header", "active-header", "continuity:seed"});
        auto identity = mode >= 3 ? "continuity:seed" : expected_anchor;
        std::size_t hits = 0;
        for (auto const& r : rows)
            if (r.first == identity) {
                ++hits;
                check(r.second.front() == h::continuity_reference_text("legacy summary"));
                check(r.second.size() == (mode >= 3 ? 1u : 2u));
            }
        check(hits == 1);
        auto repeated = capture(active_token).preparation().budget.request;
        check(wire.stable.same_seals(&repeated.stable) && observe(repeated) == rows &&
              table.summary_identity().value.token == after.token);
        // A changed cut invalidates the exact retained data observation.
        h::CutAuthority changed(h::OwnerStamp{"legacy-private", "legacy-cut", 1, 0, 1, 0});
        check(first.current(&table, &changed).code == h::TableCode::stale);
        active.push_back(message("followup", ir::Role::user, "new input"));
        auto pending = table.prepare(h::TableChange::replace,
                                     {{row("active", "active", active, ir::Json::object(), 1)}});
        check(bool(pending.outcome) && bool(table.publish(pending.ticket)));
        auto fresh = capture({pending.tokens.front()}).preparation().budget.request;
        rows.emplace_back("followup", std::vector<std::string>{"new input"});
        check(wire.stable.same_seals(&fresh.stable) && observe(fresh) == rows &&
              table.summary_identity().value.token == after.token);
    }
}
int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--legacy-model-continuity") {
        legacy_model_continuity_only();
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--ordinary-continuity") {
        ordinary_continuity_only();
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--borrowed-continuity") {
        switch_continuity_only(true);
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--switch-continuity") {
        switch_continuity_only();
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--epoch-only") {
        epoch_only();
        return 0;
    }
    check(argc == 4);
    bool stream = std::string_view(argv[3]) == "stream";
    std::error_code ec;
    auto directory =
        (std::filesystem::temp_directory_path(ec) / "pal-native-prompt-model-XXXXXX").string();
    check(!ec && ::mkdtemp(directory.data()));
    WakeConsumer consumer;
    {
        auto key = p::runtime_key::resolve(directory, p::runtime_key::Policy::create_if_pristine);
        check(key.failure.ok() && key.key);
        b::MemoryCheckpoint checkpoint(directory, std::move(*key.key), descriptors());
        check(consumer.restore(checkpoint).code == b::ColdRestoreCode::absent);
        e::OwnerCell<b::ColdMemory> memory(fresh());
        m::ModelHostPort host(4);
        check(bool(host.status()));
        turn(consumer, host, memory, mount(argv[1], argv[2]), "first", "first question", stream,
             true);
        consumer.save(checkpoint, memory, 1);
        check(checkpoint.close().ok());
    }
    {
        auto key = p::runtime_key::resolve(directory, p::runtime_key::Policy::require_existing);
        check(key.failure.ok() && key.key);
        b::MemoryCheckpoint checkpoint(directory, std::move(*key.key), descriptors());
        auto restored = consumer.restore(checkpoint);
        check(restored.code == b::ColdRestoreCode::prepared && restored.memory &&
              restored.sequence == 1);
        e::OwnerCell<b::ColdMemory> memory(std::move(*restored.memory));
        m::ModelHostPort host(4);
        check(bool(host.status()));
        turn(consumer, host, memory, mount(argv[1], argv[2]), "second", "second question", stream,
             false);
        consumer.save(checkpoint, memory, 2);
        check(checkpoint.close().ok());
    }
    auto final = b::read_cold_restore(directory, descriptors());
    check(final.code == b::ColdRestoreCode::prepared && final.memory && final.sequence == 2 &&
          final.memory->records->index().keys.size() == 2);
    std::filesystem::remove_all(directory, ec);
    check(!ec);
    std::cout << "native prompt/model checkpoint restart passed\n";
}
