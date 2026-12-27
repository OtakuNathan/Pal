#include "memory_checkpoint.hpp"
#include "../../../src/prompt/compact_projection.hpp"
#include "../../../src/checklist/owner.hpp"
#include "../../../src/persistence/runtime_key.hpp"
#include "../../../src/execution/owner_cell.hpp"
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <poll.h>
#include <source_location>

#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native Memory checkpoint driver must compile without exceptions
#endif

namespace b = pal::native_v1::bootstrap;
namespace c = pal::native_v1::checklist;
namespace h = pal::native_v1::history;
namespace p = pal::native_v1::persistence;
namespace ir = pal::native_v1::ir;
namespace e = pal::native_v1::execution;
using Code = b::MemoryCheckpointCode;

void check(bool value, std::source_location where = std::source_location::current()) {
    if (!value) {
        std::cerr << "native Memory checkpoint failed at " << where.line() << '\n';
        std::abort();
    }
}
b::ColdRestoreInput descriptors() {
    return {{"pal:resident", {{"memory", "6", {"6"}, 100}}, p::manifest::Mode::compile, {}, {}},
            {},
            ""};
}
void wait_ready(b::MemoryCheckpointAdmission receipt) {
    check(receipt.code == Code::ok && receipt.ticket && receipt.fd >= 0);
    pollfd descriptor{receipt.fd, POLLIN, 0};
    check(::poll(&descriptor, 1, 3000) == 1);
}
b::ColdRestoreResult restore(b::MemoryCheckpoint& writer) {
    auto admission = writer.begin_restore();
    check(writer.begin_restore().code == Code::busy);
    check(writer.close().code == p::Code::busy);
    check(writer.take_restore(admission.ticket + 1).transport.code == p::Code::stale);
    wait_ready(admission);
    auto joined = writer.take_restore(admission.ticket);
    check(joined.ready && joined.transport.ok() && joined.recovery);
    check(writer.take_restore(admission.ticket).transport.code == p::Code::stale);
    return std::move(*joined.recovery);
}
b::MemorySaveJoin save(b::MemoryCheckpoint& writer, e::OwnerCell<b::ColdMemory>& memory,
                       bool rebase = false) {
    auto old = writer.view();
    auto admission = memory.write([&](b::ColdMemory& state) {
        return writer.begin_save(&state, "resident_checkpoint", rebase);
    });
    if (admission.code != Code::ok)
        std::cerr << "save admission " << static_cast<int>(admission.code) << " / "
                  << static_cast<int>(admission.history.code) << " " << admission.history.diagnostic
                  << '\n';
    check(admission.code == Code::ok);
    auto pending = writer.view();
    check(pending.sequence == old.sequence && pending.cursor.table == old.cursor.table &&
          pending.cursor.keys == old.cursor.keys);
    check(memory
              .write([&](b::ColdMemory& state) {
                  return writer.begin_save(&state, "resident_checkpoint");
              })
              .code == Code::busy);
    check(writer.begin_restore().code == Code::busy && writer.close().code == p::Code::busy);
    check(writer.take_save(admission.ticket + 1).transport.code == p::Code::stale);
    wait_ready(admission);
    auto joined = writer.take_save(admission.ticket);
    check(joined.ready);
    check(writer.take_save(admission.ticket).transport.code == p::Code::stale);
    return joined;
}
b::ColdMemory fresh() {
    b::ColdMemory state;
    state.records = std::make_unique<h::TurnTable>();
    state.metadata = std::make_unique<p::memory_metadata::Owner>();
    state.cut =
        std::make_unique<h::CutAuthority>(h::OwnerStamp{"private-incarnation", "empty-cut"});
    return state;
}
void text_turn(b::ColdMemory& state, std::string id, std::string metadata = "{}") {
    auto opening = state.records->prepare_opening(
        id,
        {"{}",
         h::IngressText{id + "-user", "private question", std::move(metadata), "user_request"},
         "2026-12-07T00:00:00+00:00", std::string{}},
        false);
    check(opening.changed && bool(opening.outcome) && bool(state.records->publish(opening.ticket)));
    ir::Response response;
    response.message = {ir::Role::assistant, {ir::Text{"private answer"}}, id + "-assistant"};
    response.finish_reason = ir::Finish::stop;
    auto ref = ir::NativeValues::seal_response(std::move(response));
    check(std::holds_alternative<ir::ResponseRef>(ref));
    auto accepted = state.records->stream_response(id, std::get<ir::ResponseRef>(std::move(ref)),
                                                   false, "2026-12-07T00:00:01+00:00");
    check(bool(accepted.outcome));
    auto closed =
        state.records->prepare_record_action(id, h::CloseAction{h::CloseKind::settle}, false);
    check(closed.changed && bool(closed.outcome) && bool(state.records->publish(closed.ticket)));
}
void epoch(b::ColdMemory& state, std::uint64_t value) {
    p::memory_metadata::WriteQuery input;
    input.context_epoch = value;
    auto result =
        state.metadata->apply({p::memory_metadata::MutationKind::epoch, std::move(input), ""});
    check(result.code == p::memory_metadata::Code::ok);
}
template <class T> T checklist_value(c::Outcome<T> value) {
    check(std::holds_alternative<T>(value));
    return std::get<T>(std::move(value));
}
p::Json checklist_snapshot(c::Snapshot value) {
    auto plan = p::Json::array();
    for (auto const& item : value.plan)
        plan.push_back({{"step", item.step}, {"status", c::spelling(item.status)}});
    return {{"plan", std::move(plan)},
            {"done", value.done},
            {"total", value.plan.size()},
            {"markdown", value.markdown},
            {"active", value.active}};
}
p::Json checklist_view(c::Owner& owner) {
    auto view = checklist_value(owner.show());
    return view ? checklist_snapshot(std::move(*view)) : p::Json(nullptr);
}
void checklist_fixture() {
    c::Owner owner;
    auto output = p::Json::array();
    output.push_back(checklist_view(owner));
    output.push_back(checklist_snapshot(
        checklist_value(owner.replace({{"　第一项 ", "pending"}, {"second", "in_progress"}}))));
    auto first = checklist_value(owner.mark(" 第一项 "));
    check(first.changed && first.found && !first.cleared && first.snapshot);
    output.push_back(checklist_snapshot(std::move(*first.snapshot)));
    auto duplicate_mark = checklist_value(owner.mark("第一项"));
    check(!duplicate_mark.changed && duplicate_mark.found && !duplicate_mark.cleared);
    auto missing = checklist_value(owner.mark("missing"));
    check(!missing.changed && !missing.found && !missing.cleared);
    auto invalid = owner.replace({{" duplicate ", "pending"}, {"duplicate", "pending"}});
    check(std::get<c::Failure>(invalid).code == c::Code::duplicate);
    auto invalid_status = owner.replace({{"valid", " "}});
    check(std::get<c::Failure>(invalid_status).code == c::Code::invalid_status);
    auto before = checklist_view(owner);
    auto input = checklist_value(owner.capture());
    auto prepared = checklist_value(c::Owner::prepare_restore(std::move(input)));
    c::Owner restored;
    check(checklist_value(restored.install(std::move(prepared))));
    check(std::get<c::Failure>(restored.install(std::move(prepared))).code ==
          c::Code::stale_prepared);
    check(checklist_view(restored) == before);
    auto complete = checklist_value(restored.mark("second"));
    check(complete.cleared && complete.changed && complete.snapshot && !complete.snapshot->active);
    output.push_back(checklist_snapshot(std::move(*complete.snapshot)));
    output.push_back(checklist_view(restored));
    check(!checklist_value(restored.clear()));
    auto all_done = checklist_value(restored.replace({{"ready", "completed"}}));
    output.push_back(checklist_snapshot(std::move(all_done)));
    output.push_back(checklist_view(restored));
    std::string thousand;
    for (unsigned i = 0; i < 1000; ++i)
        thousand += "中";
    check(std::holds_alternative<c::Snapshot>(owner.replace({{thousand, ""}})));
    check(std::get<c::Failure>(owner.replace({{thousand + "中", ""}})).code ==
          c::Code::step_too_long);
    check(
        std::get<c::Failure>(owner.replace(std::vector<c::ProposedItem>(65, {"step", ""}))).code ==
        c::Code::too_many);
    check(std::get<c::Failure>(owner.replace({{"\xff", ""}})).code == c::Code::invalid_step);
    auto wrong = p::encode_value(p::Json{{"plan", p::Json::array()}});
    check(wrong.failure.ok());
    check(std::get<c::Failure>(
              c::Owner::prepare_restore({"checklist", "1", {std::move(wrong.value)}}))
              .code == c::Code::empty_plan);
    check(checklist_value(owner.show())->plan.front().step == thousand);
    std::thread foreign(
        [&] { check(std::get<c::Failure>(owner.show()).code == c::Code::wrong_owner); });
    foreign.join();
    std::cout << output.dump() << '\n';
}
void multi_module_checkpoint() {
    std::error_code error;
    auto directory =
        (std::filesystem::temp_directory_path(error) / "pal-native-multi-checkpoint-XXXXXX")
            .string();
    check(!error && ::mkdtemp(directory.data()));
    auto deployment = descriptors();
    deployment.descriptors.current.insert(deployment.descriptors.current.begin(),
                                          {"fixture-profile", "2", {"1", "2"}, 50});
    deployment.descriptors.current.push_back({"checklist", "1", {"1"}, 150});
    auto checklist = std::make_unique<c::Owner>();
    check(checklist_value(
              checklist->replace({{"private note", "pending"}, {"second note", "in_progress"}}))
              .active);
    auto contribution = [](std::string id, std::string schema, p::Json payload) {
        auto packed = p::encode_value(std::move(payload));
        check(packed.failure.ok());
        return p::ModuleContribution{std::move(id), std::move(schema), {std::move(packed.value)}};
    };
    auto parts = [&](unsigned revision) {
        return std::vector<p::ModuleContribution>{
            contribution("fixture-profile", "2",
                         {{"revision", revision}, {"value", "private profile"}}),
            checklist_value(checklist->capture())};
    };
    auto contains = [](b::ColdRestoreResult const& result, unsigned revision) {
        auto shell = p::decode_value(result.module_shell);
        check(shell.failure.ok() && shell.value["modules"].size() == 3);
        auto const& modules = shell.value["modules"];
        check(modules["fixture-profile"]["schema_version"] == "2" &&
              modules["fixture-profile"]["payload"]["revision"] == revision &&
              modules["fixture-profile"]["payload"]["value"] == "private profile");
        check(modules["checklist"]["schema_version"] == "1");
        auto const& plan = modules["checklist"]["payload"]["plan"];
        if (revision == 4)
            check(plan.is_null());
        else
            check(plan[0]["step"] == "private note" &&
                  plan[0]["status"] == (revision == 3 ? "completed" : "pending"));
    };
    {
        auto key = p::runtime_key::resolve(directory, p::runtime_key::Policy::create_if_pristine);
        check(key.failure.ok() && key.key);
        {
            auto incompatible = deployment;
            auto memory = std::find_if(incompatible.descriptors.current.begin(),
                                       incompatible.descriptors.current.end(),
                                       [](auto const& module) { return module.id == "memory"; });
            memory->schema = "7";
            memory->readable.push_back("7");
            b::MemoryCheckpoint rejected(directory, std::move(*key.key), std::move(incompatible));
            check(rejected.status().code == Code::manifest &&
                  rejected.begin_restore().code == Code::manifest);
        }
        auto current_key =
            p::runtime_key::resolve(directory, p::runtime_key::Policy::require_existing);
        check(current_key.failure.ok() && current_key.key);
        b::MemoryCheckpoint writer(directory, std::move(*current_key.key), deployment);
        check(writer.status().code == Code::ok &&
              restore(writer).code == b::ColdRestoreCode::absent);
        e::OwnerCell<b::ColdMemory> memory(fresh());
        memory.write([](b::ColdMemory& state) {
            text_turn(state, "first");
            check(b::promote_closed_prefix(&state).promoted);
            epoch(state, 9);
            return true;
        });
        auto rejected = [&](std::vector<p::ModuleContribution> offered, p::manifest::Code code,
                            std::string module) {
            auto refused = memory.write([&](b::ColdMemory& state) {
                return writer.begin_save(&state, "resident_checkpoint", std::move(offered));
            });
            check(refused.code == Code::manifest && !refused.ticket && refused.fd == -1 &&
                  refused.contribution_failure && refused.contribution_failure->code == code &&
                  refused.contribution_failure->module == module && writer.view().sequence == 0);
        };
        rejected({}, p::manifest::Code::module_set, "fixture-profile");
        auto missing = parts(1);
        missing.pop_back();
        rejected(std::move(missing), p::manifest::Code::module_set, "checklist");
        auto wrong_schema = parts(1);
        wrong_schema.front().schema_version = "1"; // readable for restore, not current for save
        rejected(std::move(wrong_schema), p::manifest::Code::unsupported_schema, "fixture-profile");
        auto duplicate = parts(1);
        duplicate.push_back(duplicate.front());
        rejected(std::move(duplicate), p::manifest::Code::duplicate_module, "fixture-profile");
        auto unknown = parts(1);
        unknown.push_back(contribution("other", "1", p::Json::object()));
        rejected(std::move(unknown), p::manifest::Code::module_set, "other");
        auto memory_override = parts(1);
        memory_override.push_back(contribution("memory", "6", p::Json::object()));
        rejected(std::move(memory_override), p::manifest::Code::module_set, "memory");
        auto empty = parts(1);
        empty.back().payload.bytes.clear();
        rejected(std::move(empty), p::manifest::Code::invalid_payload, "checklist");

        auto submit = [&](std::vector<p::ModuleContribution> offered) {
            auto admitted = memory.write([&](b::ColdMemory& state) {
                return writer.begin_save(&state, "resident_checkpoint", std::move(offered));
            });
            wait_ready(admitted);
            auto joined = writer.take_save(admitted.ticket);
            check(joined.ready &&
                  writer.take_save(admitted.ticket).transport.code == p::Code::stale);
            return joined;
        };
        auto first = submit(parts(1));
        check(first.transport.ok() && first.reply.failure.ok() && first.reply.changed &&
              first.reply.sequence == 1);
        auto noop = submit(parts(1));
        check(noop.transport.ok() && noop.reply.failure.ok() && !noop.reply.changed &&
              noop.reply.sequence == 1);
        // Module order is part of the durable snapshot bytes: a reordered contribution
        // set is a real change, not a no-op.
        auto reordered = parts(1);
        std::swap(reordered.front(), reordered.back());
        auto reordered_save = submit(std::move(reordered));
        check(reordered_save.transport.ok() && reordered_save.reply.failure.ok() &&
              reordered_save.reply.changed && reordered_save.reply.sequence == 2);
        auto update = submit(parts(2)); // order and another owner's body change
        check(update.transport.ok() && update.reply.failure.ok() && update.reply.changed &&
              update.reply.sequence == 3);
        auto malformed = parts(3);
        malformed.back().payload.bytes = {0xc0}; // MessagePack null, not a module object
        auto refusal = submit(std::move(malformed));
        check(refusal.transport.ok() && !refusal.reply.failure.ok() &&
              refusal.reply.failure.extent == p::Extent::not_applied);
        check(!writer.view().sequence);
        auto restored = restore(writer);
        check(restored.code == b::ColdRestoreCode::prepared && restored.sequence == 3 &&
              restored.memory);
        contains(restored, 2);
        auto shell = p::decode_value(restored.module_shell);
        check(shell.failure.ok());
        auto detached =
            contribution("checklist", "1", shell.value["modules"]["checklist"]["payload"]);
        auto prepared = checklist_value(c::Owner::prepare_restore(std::move(detached)));
        checklist = std::make_unique<c::Owner>();
        check(checklist_value(checklist->install(std::move(prepared))));
        check(checklist_value(checklist->mark("private note")).changed);
        check(restored.memory->records->index().keys.size() == 1 &&
              restored.memory->metadata->read().context_epoch == 9);
        e::OwnerCell<b::ColdMemory> recovered(std::move(*restored.memory));
        auto omitted = recovered.write(
            [&](b::ColdMemory& state) { return writer.begin_save(&state, "resident_checkpoint"); });
        check(omitted.code == Code::manifest && !omitted.ticket && writer.view().sequence == 3);
        recovered.write([](b::ColdMemory& state) {
            text_turn(state, "second");
            check(b::promote_closed_prefix(&state).promoted);
            epoch(state, 10);
            return true;
        });
        auto admitted = recovered.write([&](b::ColdMemory& state) {
            return writer.begin_save(&state, "resident_checkpoint", parts(3));
        });
        wait_ready(admitted);
        auto third = writer.take_save(admitted.ticket);
        check(third.ready && third.transport.ok() && third.reply.failure.ok() &&
              third.reply.changed && third.reply.sequence == 4);
        // Compact must capture the complete passive module set before
        // publishing the new History, including the actual Checklist owner.
        auto source = recovered.read([](b::ColdMemory const& state) {
            auto stamp = state.cut->read();
            check(stamp.status == h::Status::ok && stamp.stamp);
            auto frozen = state.records->capture_owned_compact_source(*stamp.stamp);
            check(bool(frozen.outcome) && frozen.pin.value && !frozen.summary_only);
            return b::MemoryArchiveSource{*stamp.stamp, std::move(frozen.pin)};
        });
        auto before_compact =
            recovered.read([](b::ColdMemory const& state) { return state.records->index().keys; });
        std::string run = "private-multi-compact";
        std::string timestamp = "2026-12-07T00:00:10+00:00";
        std::string document =
            R"({"schema":"pal.compaction.continuity.v1","kind":"pal","summary":{"summary":"Private history summarized."},"continuity":{"constraints":[],"state":[],"decisions":[],"references":[]},"retained_result_refs":[]})";
        auto candidate =
            std::get<b::CompactTextCandidate>(b::prepare_compact_text(document)).identity;
        recovered.write([&](b::ColdMemory& state) {
            check(state.cut->open_run(run, &source.stamp) == h::Status::ok);
            check(state.cut->ready_run(run, candidate) == h::Status::ok);
            return true;
        });
        auto stage = recovered.read([&](b::ColdMemory const& state) {
            return writer.begin_compact_archive(&state, source, run, candidate, "UTC");
        });
        wait_ready(stage);
        auto staged = writer.take_compact_archive(stage.ticket);
        check(staged.ready && staged.transport.ok() && staged.staged);
        auto try_install = [&](std::vector<p::ModuleContribution> offered) {
            return recovered.write([&](b::ColdMemory& state) {
                return writer.begin_install_compact_text(&state, source, run, candidate, document,
                                                         timestamp, std::move(offered));
            });
        };
        auto validate_untouched = [&] {
            check(writer.view().sequence == 4);
            recovered.read([&](b::ColdMemory const& state) {
                auto observed = state.cut->read_run(run);
                check(observed.status == h::Status::ok && observed.run &&
                      observed.run->phase == h::RunPhase::ready);
                check(state.cut->read().stamp == source.stamp &&
                      state.records->index().keys == before_compact);
                return true;
            });
        };
        auto missing_install = try_install({});
        check(!missing_install.installed && !missing_install.history_published &&
              missing_install.admission.code == Code::manifest &&
              !missing_install.admission.ticket);
        validate_untouched();
        auto malformed_install = parts(4);
        malformed_install.front().payload.bytes = {0xc0};
        auto failed_install = try_install(std::move(malformed_install));
        check(!failed_install.installed && !failed_install.history_published &&
              failed_install.admission.code == Code::manifest &&
              failed_install.admission.contribution_failure &&
              failed_install.admission.contribution_failure->module == "fixture-profile" &&
              failed_install.admission.contribution_failure->code ==
                  p::manifest::Code::invalid_payload &&
              !failed_install.admission.ticket);
        validate_untouched();
        check(checklist_value(checklist->mark("second note")).cleared);
        auto installed = try_install(parts(4));
        check(installed.installed && installed.history_published &&
              installed.admission.code == Code::ok && installed.cut && installed.cut->whole == 1);
        wait_ready(installed.admission);
        auto fourth = writer.take_save(installed.admission.ticket);
        check(fourth.ready && fourth.transport.ok() && fourth.reply.failure.ok() &&
              fourth.reply.sequence == 5 && writer.view().sequence == 5);
        auto reconcile = recovered.write(
            [&](b::ColdMemory& state) { return writer.begin_archive_reconcile(&state); });
        wait_ready(reconcile);
        auto reconciled = writer.take_archive_reconcile(reconcile.ticket);
        check(reconciled.ready && reconciled.transport.ok() && reconciled.checkpoint.ok() &&
              reconciled.archive &&
              reconciled.archive->stage == p::archive_outbox::ReconcileStage::complete &&
              reconciled.archive->receipt.code == p::archive_outbox::Code::ok);
        check(writer.close().ok());
    }
    auto recovered = b::read_cold_restore(directory, deployment);
    check(recovered.code == b::ColdRestoreCode::prepared && recovered.sequence == 5 &&
          recovered.memory);
    contains(recovered, 4);
    check(recovered.memory->records->index().keys.size() == 1 &&
          recovered.memory->records->index().keys.front().id == "compact-summary" &&
          recovered.memory->metadata->read().context_epoch == 11);
    auto wrong = b::read_cold_restore(directory, descriptors());
    check(wrong.code == b::ColdRestoreCode::manifest && !wrong.memory);
    std::filesystem::remove_all(directory, error);
    check(!error);
}
void reset_stale_checkpoint() {
    std::error_code error;
    auto directory =
        (std::filesystem::temp_directory_path(error) / "pal-native-reset-stale-XXXXXX").string();
    check(!error && ::mkdtemp(directory.data()));
    auto initial = p::runtime_key::resolve(directory, p::runtime_key::Policy::create_if_pristine);
    check(initial.failure.ok() && initial.key);
    b::MemoryCheckpoint first(directory, std::move(*initial.key), descriptors());
    check(restore(first).code == b::ColdRestoreCode::absent);
    auto memory = fresh();
    text_turn(memory, "old");
    check(b::promote_closed_prefix(&memory).promoted);
    auto saved = first.begin_save(&memory, "resident_checkpoint");
    wait_ready(saved);
    check(first.take_save(saved.ticket).reply.sequence == 1);
    auto current = p::runtime_key::resolve(directory, p::runtime_key::Policy::require_existing);
    check(current.failure.ok() && current.key);
    {
        b::MemoryCheckpoint second(directory, std::move(*current.key), descriptors());
        auto observed = restore(second);
        check(observed.code == b::ColdRestoreCode::prepared && observed.sequence == 1);
        text_turn(*observed.memory, "newer");
        check(b::promote_closed_prefix(&*observed.memory).promoted);
        auto update = second.begin_save(&*observed.memory, "resident_checkpoint");
        wait_ready(update);
        auto joined = second.take_save(update.ticket);
        check(joined.ready && joined.transport.ok() && joined.reply.failure.ok() &&
              joined.reply.sequence == 2 && second.close().ok());
    }
    auto reset = first.begin_reset(&memory, "reset-stale", "UTC", {});
    wait_ready(reset);
    auto joined = first.take_reset(reset.ticket);
    check(joined.ready && joined.transport.ok() && joined.receipt &&
          joined.receipt->source_guard.code == p::Code::stale &&
          joined.receipt->phase == p::ResetCommitMachine::State::Failed &&
          !joined.receipt->staged && !joined.receipt->saved && !joined.replacement);
    check(!first.view().sequence && memory.records->index().keys.size() == 1 && first.close().ok());
    auto verified = b::read_cold_restore(directory, descriptors());
    check(verified.code == b::ColdRestoreCode::prepared && verified.sequence == 2 &&
          verified.memory->records->index().keys.size() == 2);
    check(p::archive_outbox::inventory(directory).names.empty());
    std::filesystem::remove_all(directory, error);
    check(!error);
}
void reset_checkpoint() {
    namespace outbox = p::archive_outbox;
    using Phase = p::ResetCommitMachine::State;
    std::error_code error;
    auto directory =
        (std::filesystem::temp_directory_path(error) / "pal-native-reset-checkpoint-XXXXXX")
            .string();
    check(!error && ::mkdtemp(directory.data()));
    auto roster = descriptors();
    roster.descriptors.current.push_back({"checklist", "1", {"1"}, 150});
    auto key = p::runtime_key::resolve(directory, p::runtime_key::Policy::create_if_pristine);
    check(key.failure.ok() && key.key);
    b::MemoryCheckpoint writer(directory, std::move(*key.key), roster);
    check(restore(writer).code == b::ColdRestoreCode::absent);
    auto memory = std::make_unique<b::ColdMemory>(fresh());
    // Omitted proofs are valid only while there are no retained references.
    check(b::reference_retirement_admission(memory.get()).code == b::MemoryCheckpointCode::ok);
    memory->references.references.emplace_back();
    check(b::reference_retirement_admission(memory.get()).code ==
          b::MemoryCheckpointCode::reference_owner);
    memory->references.references.clear();
    c::Owner old_plan, blank_plan;
    check(checklist_value(old_plan.replace({{"private saved note", "pending"}})).active);
    auto save_current = [&](c::Owner& plan, std::uint64_t sequence) {
        auto offered =
            writer.begin_save(&*memory, "resident_checkpoint", {checklist_value(plan.capture())});
        wait_ready(offered);
        auto joined = writer.take_save(offered.ticket);
        check(joined.ready && joined.transport.ok() && joined.reply.failure.ok() &&
              joined.reply.sequence == sequence);
    };
    auto read_head = [&](std::uint64_t sequence, bool active) {
        auto read = b::read_cold_restore(directory, roster);
        check(read.code == b::ColdRestoreCode::prepared && read.sequence == sequence &&
              read.memory && !read.upgraded);
        auto shell = p::decode_value(std::move(read.module_shell));
        check(shell.failure.ok());
        auto const& plan = shell.value["modules"]["checklist"]["payload"]["plan"];
        check(active ? plan.is_array() && plan[0]["step"] == "private saved note" : plan.is_null());
        return std::move(read.memory);
    };
    text_turn(*memory, "first");
    check(b::promote_closed_prefix(&*memory).promoted);
    epoch(*memory, 5);
    save_current(old_plan, 1);
    auto before = writer.view();
    auto old_cut = memory->cut->read().stamp;
    auto invalid = writer.begin_reset(&*memory, "reset-refused", "UTC", {});
    check(invalid.code == Code::manifest && !invalid.ticket && writer.view().sequence == 1);
    invalid = writer.begin_reset(&*memory, "reset-zone", "Not/A_Timezone",
                                 {checklist_value(blank_plan.capture())});
    check(invalid.code == Code::archive && !invalid.ticket && writer.view().sequence == 1);
    auto old_keys = read_head(1, true)->records->index().keys;
    check(old_keys.size() == 1 && old_keys.front().id == "first");
    check(outbox::inventory(directory).names.empty());
    // A refused stage must leave the original durable graph intact. The
    // layout cannot be initialized over this unrelated fixture entry.
    auto calendar = std::filesystem::path(directory) / "data/conversation-history";
    {
        std::ofstream obstacle(calendar);
        check(bool(obstacle));
    }
    auto denied = writer.begin_reset(&*memory, "reset-stage-refused", "UTC",
                                     {checklist_value(blank_plan.capture())});
    wait_ready(denied);
    auto failed = writer.take_reset(denied.ticket);
    check(failed.ready && failed.transport.ok() && failed.receipt &&
          failed.receipt->phase == Phase::Failed && failed.receipt->staged &&
          !p::reset_archive_committed(*failed.receipt->staged) && !failed.receipt->saved &&
          !failed.replacement);
    check(memory->records->index().keys == before.cursor.keys &&
          memory->cut->read().stamp == old_cut);
    check(read_head(1, true)->records->index().keys.size() == 1);
    check(std::filesystem::remove(calendar, error) && !error);
    // Re-observe the authenticated head rather than retrying the failed job.
    auto observed = restore(writer);
    check(observed.code == b::ColdRestoreCode::prepared && observed.sequence == 1);
    memory = std::move(observed.memory);
    auto run = [&](std::string operation, std::uint64_t sequence) {
        auto old_index = memory->records->index().keys;
        auto old_stamp = memory->cut->read().stamp;
        auto offered = writer.begin_reset(&*memory, std::move(operation), "UTC",
                                          {checklist_value(blank_plan.capture())});
        check(offered.code == Code::ok && writer.view().sequence == sequence - 1);
        check(
            writer
                .begin_save(&*memory, "resident_checkpoint", {checklist_value(old_plan.capture())})
                .code == Code::busy);
        check(writer.take_reset(offered.ticket + 1).transport.code == p::Code::stale);
        check(writer.close().code == p::Code::busy);
        wait_ready(offered);
        auto joined = writer.take_reset(offered.ticket);
        check(joined.ready && joined.transport.ok() && joined.receipt && joined.receipt->saved &&
              joined.receipt->saved->failure.ok() && joined.receipt->saved->sequence == sequence &&
              joined.receipt->saved->changed && joined.replacement);
        check(memory->records->index().keys == old_index && memory->cut->read().stamp == old_stamp);
        check(joined.replacement->records->index().keys.empty() &&
              joined.replacement->cut->read().stamp->incarnation != old_stamp->incarnation &&
              joined.replacement->metadata->read().context_epoch == 0);
        check(writer.take_reset(offered.ticket).transport.code == p::Code::stale);
        return joined;
    };
    auto first = run("reset-first", 2);
    check(first.receipt->phase == Phase::Done && first.receipt->reconciled &&
          first.receipt->reconciled->complete());
    check(writer.begin_save(&*memory, "resident_checkpoint", {checklist_value(old_plan.capture())})
              .code == Code::graph_mismatch);
    memory = std::move(first.replacement);
    check(read_head(2, false)->records->index().keys.empty());
    check(outbox::inventory(directory).names.empty());
    text_turn(*memory, "second");
    check(b::promote_closed_prefix(&*memory).promoted);
    save_current(blank_plan, 3);
    // With the current layout already present, obstruct only calendar
    // publication. The target checkpoint legitimately commits, but the
    // resident cannot save another turn until its archive debt joins.
    auto backup = std::filesystem::path(directory) / "private-calendar-backup";
    std::filesystem::rename(calendar, backup, error);
    check(!error);
    {
        std::ofstream obstacle(calendar);
        check(bool(obstacle));
    }
    auto second = run("reset-second", 4);
    check(second.receipt->phase == Phase::Failed && second.receipt->reconciled &&
          !second.receipt->reconciled->complete());
    memory = std::move(second.replacement);
    check(read_head(4, false)->records->index().keys.empty());
    check(
        writer.begin_save(&*memory, "resident_checkpoint", {checklist_value(blank_plan.capture())})
            .code == Code::archive);
    check(writer.begin_reset(&*memory, "reset-busy", "UTC", {checklist_value(blank_plan.capture())})
              .code == Code::archive);
    check(outbox::inventory(directory).names.size() == 1);
    check(std::filesystem::remove(calendar, error) && !error);
    std::filesystem::rename(backup, calendar, error);
    check(!error);
    auto reconcile = writer.begin_archive_reconcile(&*memory);
    wait_ready(reconcile);
    auto joined = writer.take_archive_reconcile(reconcile.ticket);
    check(joined.ready && joined.transport.ok() && joined.checkpoint.ok() && joined.archive &&
          joined.archive->complete());
    check(outbox::inventory(directory).names.empty());
    auto retained =
        writer.begin_save(&*memory, "resident_reset", {checklist_value(blank_plan.capture())});
    wait_ready(retained);
    auto saved = writer.take_save(retained.ticket);
    check(saved.ready && saved.transport.ok() && saved.reply.failure.ok());
    check(writer.close().ok());
    auto final = read_head(saved.reply.sequence, false);
    check(final->records->index().keys.empty() &&
          final->cut->read().stamp == memory->cut->read().stamp);
    std::set<std::string> archived;
    for (auto const& entry : std::filesystem::directory_iterator(calendar, error)) {
        check(!error);
        if (entry.path().extension() != ".jsonl")
            continue;
        std::ifstream stream(entry.path());
        std::string line;
        while (std::getline(stream, line)) {
            auto row = p::Json::parse(line, nullptr, false);
            check(!row.is_discarded());
            if (row["type"] == "message")
                check(archived.insert(row["message_id"].get<std::string>()).second);
        }
        check(stream.eof());
    }
    check(archived == std::set<std::string>{"first-user", "first-assistant", "second-user",
                                            "second-assistant"});
    std::filesystem::remove_all(directory, error);
    check(!error);
}
void active_tail_compact(std::optional<std::string> private_seed_root = {}, bool sampled = false) {
    namespace archive = p::archive_outbox;
    namespace pr = pal::native_v1::prompt;
    std::error_code error;
    auto directory =
        private_seed_root
            ? *private_seed_root
            : (std::filesystem::temp_directory_path(error) / "pal-native-active-compact-XXXXXX")
                  .string();
    check(!error && (private_seed_root ? std::filesystem::is_directory(directory, error)
                                       : ::mkdtemp(directory.data()) != nullptr));
    {
        auto key = p::runtime_key::resolve(directory, p::runtime_key::Policy::create_if_pristine);
        check(key.failure.ok() && key.key);
        b::MemoryCheckpoint writer(directory, std::move(*key.key), descriptors());
        check(restore(writer).code == b::ColdRestoreCode::absent);
        e::OwnerCell<b::ColdMemory> memory(fresh());
        auto authors = [](std::string text) {
            return std::vector<pr::EpochContribution>{
                {{"identity", "system", "", "", 10, 0, true, false, false},
                 {"fixture.identity", "", false, false},
                 std::move(text),
                 {}}};
        };
        auto projection = memory.write([&](b::ColdMemory& state) {
            auto opening = state.records->prepare_opening(
                "left",
                {"{}", h::IngressText{"left-user", "private left question", "{}", "user_request"},
                 "2026-12-07T00:00:00+00:00", std::string{}},
                false);
            check(opening.outcome && opening.changed && state.records->publish(opening.ticket));
            auto initial =
                std::get<pr::EpochObservation>(pr::observe_epoch(&*state.records, &*state.cut));
            auto prepared = std::get<pr::EpochPrepared>(pr::prepare_epoch(
                &*state.records, &*state.cut,
                {initial, "left", "private-continuity", opening.token, authors("old fixed prompt")},
                false));
            check(prepared.mutation.changed && state.records->publish(prepared.mutation.ticket));
            ir::Response response;
            response.message = {
                ir::Role::assistant, {ir::Text{"private left answer"}}, "left-assistant"};
            response.finish_reason = ir::Finish::stop;
            auto ref =
                std::get<ir::ResponseRef>(ir::NativeValues::seal_response(std::move(response)));
            check(bool(
                state.records
                    ->stream_response("left", std::move(ref), false, "2026-12-07T00:00:01+00:00")
                    .outcome));
            auto terminal = state.records->prepare_record_action(
                "left", h::CloseAction{h::CloseKind::settle}, false);
            check(terminal.outcome && terminal.changed && state.records->publish(terminal.ticket));
            auto current = state.cut->read();
            check(current.status == h::Status::ok && current.stamp);
            auto stamp = *current.stamp;
            stamp.cut_id = "left-cut";
            stamp.whole = 1;
            stamp.revision = 1;
            auto promoted = state.cut->prepare(h::Change::promote, &*current.stamp, stamp);
            check(promoted.status == h::Status::ok &&
                  state.cut->publish(promoted.ticket).status == h::Status::ok);
            auto right_opening = state.records->prepare_opening(
                "right",
                {"{}",
                 h::IngressText{"right-user", "private retained active question", "{}",
                                "user_request"},
                 "2026-12-07T00:00:02+00:00", std::string{}},
                false);
            check(right_opening.outcome && right_opening.changed &&
                  state.records->publish(right_opening.ticket));
            if (sampled) {
                ir::Response answer;
                answer.message = {
                    ir::Role::assistant, {ir::Text{"private sampled answer"}}, "right-answer"};
                answer.finish_reason = ir::Finish::stop;
                auto sealed =
                    std::get<ir::ResponseRef>(ir::NativeValues::seal_response(std::move(answer)));
                auto accepted = state.records->stream_response("right", std::move(sealed), false,
                                                               "2026-12-07T00:00:03+00:00");
                check(bool(accepted.outcome));
                check(std::holds_alternative<h::TableOutcome>(state.records->compact_extent(
                    stamp, h::TurnKey{"right", accepted.token.value})));
                h::InterjectionAppend pending{
                    {h::InterjectionMember{
                        h::IngressText{"pending", "not sampled yet", "{}", "user_interjection"},
                        "pending"}},
                    false,
                    "2026-12-07T00:00:04+00:00",
                    "right"};
                auto appended =
                    state.records->prepare_interjection("right", std::move(pending), false);
                check(appended.outcome && appended.changed &&
                      state.records->publish(appended.ticket));
                right_opening.token = appended.token;
            }
            check(std::holds_alternative<h::TableOutcome>(
                pr::capture_compact_projection(&*state.records, &*state.cut)));
            return std::get<pr::CompactProjection>(pr::capture_compact_projection(
                &*state.records, &*state.cut, {}, false, authors("new fixed prompt"),
                h::TurnKey{"right", right_opening.token.value}));
        });
        auto contains_id = [](auto const& ids, std::string id) {
            return std::ranges::find(ids, id) != ids.end();
        };
        check(contains_id(projection.source.ids, "left-user") &&
              contains_id(projection.source.ids, "right-user") == sampled &&
              contains_id(projection.source.ids, "right-answer") == sampled);
        check(projection.successor.value &&
              contains_id(projection.successor.value->ids, "right-user") != sampled &&
              !contains_id(projection.successor.value->ids, "left-user"));
        auto source =
            b::MemoryArchiveSource{projection.stamp, projection.source_pin, projection.active_tail};
        check(save(writer, memory).reply.sequence == 1);
        auto run = std::string("private-active-compact");
        auto timestamp = std::string("2026-12-07T00:00:10+00:00");
        auto document = std::string(
            R"({"schema":"pal.compaction.continuity.v1","kind":"pal","summary":{"summary":"Private history summarized."},"continuity":{"constraints":[],"state":[],"decisions":[],"references":[]},"retained_result_refs":[]})");
        auto candidate =
            std::get<b::CompactTextCandidate>(b::prepare_compact_text(document)).identity;
        memory.write([&](b::ColdMemory& state) {
            check(state.cut->open_run(run, &source.stamp) == h::Status::ok);
            check(state.cut->ready_run(run, candidate) == h::Status::ok);
            return true;
        });
        auto stage = [&](b::MemoryArchiveSource value) {
            return memory.read([&](b::ColdMemory const& state) {
                return writer.begin_compact_archive(&state, std::move(value), run, candidate, "UTC",
                                                    projection.next_preamble);
            });
        };
        auto install = [&](b::MemoryArchiveSource value) {
            return memory.write([&](b::ColdMemory& state) {
                return writer.begin_install_compact_text(&state, std::move(value), run, candidate,
                                                         document, timestamp);
            });
        };
        auto idle = source;
        idle.active_tail.reset();
        check(stage(idle).code == Code::history);
        auto foreign = source;
        foreign.active_tail->id = "left";
        check(stage(foreign).code == Code::history);
        foreign = source;
        ++foreign.active_tail->token;
        check(stage(foreign).code == Code::history);
        auto offered = stage(source);
        wait_ready(offered);
        auto staged = writer.take_compact_archive(offered.ticket);
        check(staged.ready && staged.transport.ok() && staged.staged &&
              staged.staged->active_tail == source.active_tail);
        // A genuine owner mutation after archive staging invalidates the
        // exact active token. No L retirement or durable publication occurs.
        auto next = memory.write([&](b::ColdMemory& state) {
            h::InterjectionAppend request{
                {h::InterjectionMember{h::IngressText{"right-extra", "private retained extra", "{}",
                                                      "user_interjection"},
                                       "extra"}},
                false,
                "2026-12-07T00:00:03+00:00",
                "right"};
            auto added = state.records->prepare_interjection("right", std::move(request), false);
            check(added.outcome && added.changed && state.records->publish(added.ticket));
            return h::TurnKey{"right", added.token.value};
        });
        auto stale = install(source);
        check(!stale.installed && !stale.history_published &&
              stale.admission.code == Code::history && writer.view().sequence == 1);
        auto recaptured = memory.read([&](b::ColdMemory const& state) {
            auto invalid = pr::validate_compact_source(&*state.records, &*state.cut, &projection);
            check(invalid && invalid->code == h::TableCode::stale);
            return std::get<pr::CompactProjection>(pr::capture_compact_projection(
                &*state.records, &*state.cut, {}, false, authors("new fixed prompt"), next));
        });
        check(recaptured.successor.value &&
              contains_id(recaptured.successor.value->ids, "right-user") != sampled &&
              contains_id(recaptured.successor.value->ids, "right-extra") &&
              !contains_id(recaptured.successor.value->ids, "left-user"));
        projection = std::move(recaptured);
        source = {projection.stamp, projection.source_pin, projection.active_tail};
        check(install(source).admission.code == Code::archive); // cannot borrow prior stage
        auto right_before = memory.read([&](b::ColdMemory const& state) {
            return state.records->read("right", {next.token}).payload;
        });
        check(!right_before.empty());
        offered = stage(source);
        wait_ready(offered);
        staged = writer.take_compact_archive(offered.ticket);
        check(staged.ready && staged.transport.ok() && staged.staged &&
              staged.staged->active_tail == source.active_tail);
        auto installed = install(source);
        check(installed.installed && installed.history_published &&
              installed.admission.code == Code::ok && installed.cut && installed.cut->whole == 1);
        check(installed.retired == std::vector<std::string>{"left"});
        check(memory.read([&](b::ColdMemory const& state) {
            auto successor = state.records->lookup("right").token;
            check(successor.value == installed.active_successor.value &&
                  (successor.value != next.token) == sampled);
            auto remaining = state.records->read("right", successor).payload;
            return (remaining == right_before) != sampled &&
                   remaining.find("private retained extra") != remaining.npos &&
                   remaining.find("right-answer") == remaining.npos &&
                   state.records->is_active("right").seen;
        }));
        check(
            memory
                .write([&](b::ColdMemory& state) { return writer.begin_archive_reconcile(&state); })
                .code == Code::busy);
        wait_ready(installed.admission);
        auto durable = writer.take_save(installed.admission.ticket);
        check(durable.ready && durable.transport.ok() && durable.reply.failure.ok() &&
              durable.reply.sequence == 2);
        check(memory
                  .write([&](b::ColdMemory& state) {
                      return writer.begin_save(&state, "resident_checkpoint");
                  })
                  .code == Code::archive);
        if (private_seed_root) {
            // Test-only recovery seed: the authenticated active-tail compact
            // checkpoint exists, but the actual archive effect has not run.
            check(!archive::inventory(directory).names.empty());
            check(writer.close().ok());
            return;
        }
        auto calendar = std::filesystem::path(directory) / "data/conversation-history";
        auto backup = calendar.parent_path() / "private-calendar-backup";
        bool existed = std::filesystem::exists(calendar, error);
        check(!error);
        if (existed) {
            std::filesystem::rename(calendar, backup, error);
            check(!error);
        }
        {
            std::ofstream obstruction(calendar);
            obstruction << "private fixture obstruction";
            check(bool(obstruction));
        }
        auto reconcile = memory.write(
            [&](b::ColdMemory& state) { return writer.begin_archive_reconcile(&state); });
        wait_ready(reconcile);
        auto refused = writer.take_archive_reconcile(reconcile.ticket);
        check(refused.ready && refused.transport.ok() && refused.checkpoint.ok() &&
              refused.archive && refused.archive->stage != archive::ReconcileStage::complete);
        check(memory
                  .write([&](b::ColdMemory& state) {
                      return writer.begin_save(&state, "resident_checkpoint");
                  })
                  .code == Code::archive);
        std::filesystem::remove(calendar, error);
        check(!error);
        if (existed) {
            std::filesystem::rename(backup, calendar, error);
            check(!error);
        }
        reconcile = memory.write(
            [&](b::ColdMemory& state) { return writer.begin_archive_reconcile(&state); });
        wait_ready(reconcile);
        auto reconciled = writer.take_archive_reconcile(reconcile.ticket);
        check(reconciled.ready && reconciled.transport.ok() && reconciled.checkpoint.ok() &&
              reconciled.archive &&
              reconciled.archive->stage == archive::ReconcileStage::complete &&
              reconciled.archive->receipt.code == archive::Code::ok);
        memory.read([&](b::ColdMemory const& state) {
            auto now =
                std::get<pr::EpochObservation>(pr::observe_epoch(&*state.records, &*state.cut));
            check(!now.cold() && now.epoch != projection.epoch.epoch);
            auto preamble = state.records->preamble_batch(now.epoch, now.preamble);
            check(preamble.outcome && preamble.messages && preamble.messages->size() == 1);
            auto text = std::get<ir::Text>(preamble.messages->front().parts.front()).text;
            check(text.find("new fixed prompt") != text.npos &&
                  text.find("old fixed prompt") == text.npos);
            return true;
        });
        auto repeated = save(writer, memory);
        check(repeated.transport.ok() && repeated.reply.failure.ok() && !repeated.reply.changed &&
              repeated.reply.sequence == 2);
        check(writer.close().ok());
    }
    auto restored = b::read_cold_restore(directory, descriptors());
    check(restored.code == b::ColdRestoreCode::prepared && restored.sequence == 2 &&
          restored.memory);
    auto keys = restored.memory->records->index().keys;
    check(keys.size() == 2 && keys.front().id == "compact-summary" && keys.back().id == "right" &&
          restored.memory->records->is_active("right").seen);
    auto payload = restored.memory->records->read("right", {keys.back().token}).payload;
    check((payload.find("private retained active question") != payload.npos) != sampled &&
          payload.find("private retained extra") != payload.npos);
    std::set<std::string> archived;
    auto calendar = std::filesystem::path(directory) / "data/conversation-history";
    for (auto const& entry : std::filesystem::directory_iterator(calendar)) {
        if (entry.path().extension() != ".jsonl")
            continue;
        std::ifstream stream(entry.path());
        std::string line;
        while (std::getline(stream, line)) {
            auto parsed = ir::parse_json(line);
            auto* value = std::get_if<ir::Json>(&parsed);
            check(value && value->is_object());
            if ((*value)["type"] == "message")
                archived.insert((*value)["message_id"].get<std::string>());
        }
    }
    if (sampled)
        check(archived ==
              std::set<std::string>{"left-user", "left-assistant", "right-user", "right-answer"});
    else
        check(archived == std::set<std::string>{"left-user", "left-assistant"});
    check(p::archive_outbox::inventory(directory).names.empty());
    std::filesystem::remove_all(directory, error);
    check(!error);
}
void round_fifo() {
    std::error_code error;
    auto path = std::filesystem::temp_directory_path(error) / "pal-native-round-fifo-XXXXXX";
    check(!error);
    auto directory = path.string();
    check(::mkdtemp(directory.data()) != nullptr);
    {
        auto key = p::runtime_key::resolve(directory, p::runtime_key::Policy::create_if_pristine);
        check(key.failure.ok() && key.key);
        b::MemoryCheckpoint writer(directory, std::move(*key.key), descriptors());
        auto absent = restore(writer);
        check(absent.code == b::ColdRestoreCode::absent);
        e::OwnerCell<b::ColdMemory> memory(fresh());
        memory.write([](b::ColdMemory& state) {
            text_turn(state, "sync-one");
            return true;
        });
        auto initial = save(writer, memory);
        check(initial.reply.failure.ok() && initial.reply.sequence == 1);
        memory.write([](b::ColdMemory& state) {
            text_turn(state, "queued-two");
            return true;
        });
        auto q1 = memory.write([&](b::ColdMemory& state) {
            return writer.begin_round_save_queued(&state, "round", {});
        });
        check(q1.code == Code::ok && q1.queued && !q1.ticket && q1.fd < 0 &&
              writer.round_queue_active() && writer.view().sequence == 1);
        memory.write([](b::ColdMemory& state) {
            text_turn(state, "queued-three");
            return true;
        });
        auto q2 = memory.write([&](b::ColdMemory& state) {
            return writer.begin_round_save_queued(&state, "round", {});
        });
        check(q2.code == Code::ok && q2.queued && writer.view().sequence == 1);
        // Other physical save commands are fenced while the FIFO owns writes.
        check(
            memory
                .write([&](b::ColdMemory& state) { return writer.begin_archive_reconcile(&state); })
                .code == Code::busy);
        auto flush = writer.begin_round_flush();
        check(flush.code == Code::ok && flush.ticket && flush.fd >= 0);
        wait_ready(flush);
        auto flushed = writer.take_round_flush(flush.ticket);
        check(flushed.ready && flushed.transport.ok() && flushed.reply.failure.ok());
        check(flushed.reply.sequence == 3 && !flushed.reply.changed &&
              !writer.round_queue_active() && writer.view().sequence == 3);
        check(writer.view().cursor.keys.size() == 3 &&
              writer.take_round_flush(flush.ticket).transport.code == p::Code::stale);
        memory.write([](b::ColdMemory& state) {
            text_turn(state, "queued-four");
            return true;
        });
        check(memory
                  .write([&](b::ColdMemory& state) {
                      return writer.begin_round_save_queued(&state, "round", {});
                  })
                  .queued);
        memory.write([](b::ColdMemory& state) {
            text_turn(state, "final-close");
            return true;
        });
        auto barrier = memory.write(
            [&](b::ColdMemory& state) { return writer.begin_save(&state, "resident_checkpoint"); });
        check(barrier.code == Code::ok && barrier.ticket && barrier.fd >= 0);
        wait_ready(barrier);
        auto closed = writer.take_save(barrier.ticket);
        check(closed.ready && closed.transport.ok() && closed.reply.failure.ok());
        check(closed.reply.sequence == 5 && closed.reply.changed && !writer.round_queue_active() &&
              writer.view().sequence == 5);
        check(writer.close().ok());
    }
    auto final = b::read_cold_restore(directory, descriptors());
    check(final.code == b::ColdRestoreCode::prepared && final.sequence == 5 && final.memory &&
          final.memory->records->index().keys.size() == 5);
    std::filesystem::remove_all(directory, error);
    check(!error);
}
void round_fifo_failure() {
    std::error_code error;
    auto path =
        std::filesystem::temp_directory_path(error) / "pal-native-round-fifo-failure-XXXXXX";
    check(!error);
    auto directory = path.string();
    check(::mkdtemp(directory.data()) != nullptr);
    {
        auto key = p::runtime_key::resolve(directory, p::runtime_key::Policy::create_if_pristine);
        check(key.failure.ok() && key.key);
        b::MemoryCheckpoint writer(directory, std::move(*key.key), descriptors());
        check(restore(writer).code == b::ColdRestoreCode::absent);
        e::OwnerCell<b::ColdMemory> memory(fresh());
        memory.write([](b::ColdMemory& state) {
            text_turn(state, "first");
            return true;
        });
        check(save(writer, memory).reply.sequence == 1);
        auto other_key =
            p::runtime_key::resolve(directory, p::runtime_key::Policy::require_existing);
        check(other_key.failure.ok() && other_key.key);
        b::MemoryCheckpoint other(directory, std::move(*other_key.key), descriptors());
        auto other_restored = restore(other);
        check(other_restored.code == b::ColdRestoreCode::prepared && other_restored.memory);
        e::OwnerCell<b::ColdMemory> other_memory(std::move(*other_restored.memory));
        other_memory.write([](b::ColdMemory& state) {
            text_turn(state, "other-writer");
            return true;
        });
        check(save(other, other_memory).reply.sequence == 2);
        memory.write([](b::ColdMemory& state) {
            text_turn(state, "stale-queued");
            return true;
        });
        check(memory
                  .write([&](b::ColdMemory& state) {
                      return writer.begin_round_save_queued(&state, "round", {});
                  })
                  .queued);
        // The queued write observes the stale head; a flush reports the sticky
        // failure and invalidates this writer without resubmitting anything.
        auto flush = writer.begin_round_flush();
        check(flush.code == Code::ok && flush.ticket && flush.fd >= 0);
        wait_ready(flush);
        auto flushed = writer.take_round_flush(flush.ticket);
        check(flushed.ready && flushed.transport.ok() &&
              flushed.reply.failure.code == p::Code::stale);
        check(!writer.round_queue_active() && !writer.view().sequence &&
              writer.view().code == Code::ok);
        check(memory
                  .write([&](b::ColdMemory& state) {
                      return writer.begin_save(&state, "resident_checkpoint");
                  })
                  .code == Code::unobserved);
        check(other.close().ok());
        check(writer.close().ok());
    }
    std::filesystem::remove_all(directory, error);
    check(!error);
}
int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--round-fifo") {
        round_fifo();
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--round-fifo-failure") {
        round_fifo_failure();
        return 0;
    }
    if (argc == 3 && std::string_view(argv[1]) == "--seed-active-tail-compact") {
        active_tail_compact(std::string(argv[2]));
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--active-tail-compact") {
        active_tail_compact();
        active_tail_compact({}, true);
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--reset-stale") {
        reset_stale_checkpoint();
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--reset") {
        reset_checkpoint();
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--checklist") {
        checklist_fixture();
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--multi-module") {
        multi_module_checkpoint();
        return 0;
    }
    check(argc == 1);

    std::error_code error;
    auto path = std::filesystem::temp_directory_path(error) / "pal-native-memory-checkpoint-XXXXXX";
    check(!error);
    auto directory = path.string();
    check(::mkdtemp(directory.data()) != nullptr);
    {
        auto key = p::runtime_key::resolve(directory, p::runtime_key::Policy::create_if_pristine);
        check(key.failure.ok() && key.key);
        b::MemoryCheckpoint writer(directory, std::move(*key.key), descriptors());
        check(writer.status().code == Code::ok && !writer.view().sequence);
        e::OwnerCell<b::ColdMemory> memory(fresh());
        check(memory
                  .write([&](b::ColdMemory& state) {
                      return writer.begin_save(&state, "resident_checkpoint");
                  })
                  .code == Code::unobserved);
        auto absent = restore(writer);
        check(absent.code == b::ColdRestoreCode::absent && writer.view().sequence == 0 &&
              !absent.memory);
        memory.write([](b::ColdMemory& state) {
            text_turn(state, "first");
            auto current = state.cut->read();
            check(current.status == h::Status::ok && current.stamp);
            auto next = *current.stamp;
            next.cut_id = "first-cut";
            next.whole = 1;
            next.revision = 1;
            auto prepared = state.cut->prepare(h::Change::promote, &*current.stamp, next);
            check(prepared.status == h::Status::ok &&
                  state.cut->publish(prepared.ticket).status == h::Status::ok);
            check(state.cut->open_run("private-abandoned-run", &next) == h::Status::ok);
            check(state.cut->ready_run("private-abandoned-run", "private-candidate") ==
                  h::Status::ok);
            epoch(state, 8);
            return true;
        });
        auto first = save(writer, memory);
        check(first.transport.ok() && first.reply.failure.ok() && first.reply.changed &&
              first.reply.sequence == 1);
        auto baseline = writer.view();
        check(baseline.sequence == 1 && baseline.cursor.table && baseline.cursor.keys.size() == 1);
        memory.write([](b::ColdMemory& state) {
            text_turn(state, "second");
            epoch(state, 9);
            return true;
        });
        auto delta = save(writer, memory);
        check(delta.transport.ok() && delta.reply.failure.ok() && delta.reply.changed &&
              delta.reply.sequence == 2);
        auto incremental = writer.view();
        check(incremental.sequence == 2 && incremental.cursor.table == baseline.cursor.table &&
              incremental.cursor.keys.size() == 2 &&
              incremental.cursor.keys.front() == baseline.cursor.keys.front());
        auto noop = save(writer, memory);
        check(noop.transport.ok() && noop.reply.failure.ok() && !noop.reply.changed &&
              noop.reply.sequence == 2);
        check(writer.view().cursor.keys == incremental.cursor.keys);
        check(writer.close().ok());
    }
    // Actual encrypted journal bytes retain the abandoned diagnostic, while
    // the independent recovery owner never resumes that compact run.
    {
        auto key = p::runtime_key::resolve(directory, p::runtime_key::Policy::require_existing);
        check(key.failure.ok() && key.key);
        p::Journal reader(directory, std::move(*key.key), true);
        auto journal = reader.read();
        reader.close();
        check(journal.failure.ok() && journal.sequence == 2);
        auto raw = p::decode_value(std::move(journal.snapshot));
        check(raw.failure.ok());
        auto const& payload = raw.value["modules"]["memory"]["payload"];
        check(payload["l1_turns"].size() == 2 && payload["context_epoch"] == 9 &&
              payload["history_root"]["abandoned_run"]["phase"] == "ready" &&
              payload["history_root"]["abandoned_run"]["run_id"] == "private-abandoned-run");
    }
    {
        auto key = p::runtime_key::resolve(directory, p::runtime_key::Policy::require_existing);
        check(key.failure.ok() && key.key);
        b::MemoryCheckpoint writer(directory, std::move(*key.key), descriptors());
        auto restored = restore(writer);
        check(restored.code == b::ColdRestoreCode::prepared && restored.memory &&
              writer.view().sequence == 2 && !writer.view().cursor.table);
        e::OwnerCell<b::ColdMemory> memory(std::move(*restored.memory));
        memory.read([](b::ColdMemory const& state) {
            auto facts = state.cut->checkpoint_facts();
            check(facts.status == h::Status::ok &&
                  facts.stamp == h::OwnerStamp{"private-incarnation", "first-cut", 1, 0, 1, 0} &&
                  !facts.abandoned);
            check(state.metadata->read().context_epoch == 9 &&
                  state.records->index().keys.size() == 2);
            return true;
        });
        // A second authentic writer advances the head. The first cannot
        // overwrite using its stale observation or retry it automatically.
        auto other_key =
            p::runtime_key::resolve(directory, p::runtime_key::Policy::require_existing);
        check(other_key.failure.ok() && other_key.key);
        b::MemoryCheckpoint other(directory, std::move(*other_key.key), descriptors());
        auto other_restored = restore(other);
        check(other_restored.code == b::ColdRestoreCode::prepared && other_restored.memory);
        e::OwnerCell<b::ColdMemory> other_memory(std::move(*other_restored.memory));
        other_memory.write([](b::ColdMemory& state) {
            epoch(state, 10);
            return true;
        });
        auto next = save(other, other_memory);
        check(next.transport.ok() && next.reply.failure.ok() && next.reply.sequence == 3);
        check(other.close().ok());
        memory.write([](b::ColdMemory& state) {
            epoch(state, 99);
            return true;
        });
        auto stale = save(writer, memory);
        check(stale.transport.ok() && stale.reply.failure.code == p::Code::stale &&
              stale.reply.failure.extent == p::Extent::not_applied);
        check(!writer.view().sequence && !writer.view().cursor.table);
        check(memory
                  .write([&](b::ColdMemory& state) {
                      return writer.begin_save(&state, "resident_checkpoint");
                  })
                  .code == Code::unobserved);
        auto current = restore(writer);
        check(current.code == b::ColdRestoreCode::prepared && current.memory &&
              writer.view().sequence == 3 && current.memory->metadata->read().context_epoch == 10);
        check(memory
                  .write([&](b::ColdMemory& state) {
                      return writer.begin_save(&state, "resident_checkpoint");
                  })
                  .code == Code::graph_mismatch);
        // The existing result protection owner has not been attached to this
        // independent Memory-only graph. Do not drop or dereference any ref.
        e::OwnerCell<b::ColdMemory> with_ref(std::move(*current.memory));
        with_ref.write([](b::ColdMemory& state) {
            text_turn(
                state, "reference",
                R"({"result_snapshots":[{"snapshot_id":"fixture","path":"never-opened","digest":"fixture","size_bytes":1}]})");
            return true;
        });
        auto refused = with_ref.write(
            [&](b::ColdMemory& state) { return writer.begin_save(&state, "resident_checkpoint"); });
        check(refused.code == Code::reference_owner && !refused.ticket &&
              writer.view().sequence == 3);
        check(writer.close().ok());
    }
    auto final = b::read_cold_restore(directory, descriptors());
    check(final.code == b::ColdRestoreCode::prepared && final.sequence == 3 && final.memory &&
          final.memory->metadata->read().context_epoch == 10 &&
          final.memory->records->index().keys.size() == 2);
    std::filesystem::remove_all(directory, error);
    check(!error);
}
