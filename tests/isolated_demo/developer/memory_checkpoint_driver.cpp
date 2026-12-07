#include "memory_checkpoint.hpp"
#include "../../../experiments/native_core/persistence/runtime_key.hpp"
#include "../../../experiments/native_core/execution/owner_cell.hpp"
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <poll.h>
#include <source_location>

#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native Memory checkpoint driver must compile without exceptions
#endif

namespace b = pal::native_v1::bootstrap;
namespace h = pal::native_v1::history;
namespace p = pal::native_v1::persistence;
namespace ir = pal::native_v1::ir;
namespace e = pal::native_v1::execution;
using Code = b::MemoryCheckpointCode;

void check(bool value, std::source_location where = std::source_location::current()) {
  if(!value) {
    std::cerr << "native Memory checkpoint failed at " << where.line() << '\n';
    std::abort();
  }
}
b::ColdRestoreInput descriptors() { return {{"pal:resident", {{"memory", "6", {"6"}, 100}}, p::manifest::Mode::compile, {}, {}}, {}, ""}; }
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
b::MemorySaveJoin save(b::MemoryCheckpoint& writer, e::OwnerCell<b::ColdMemory>& memory, bool rebase = false) {
  auto old = writer.view();
  auto admission = memory.write([&](b::ColdMemory& state) { return writer.begin_save(state, "resident_checkpoint", rebase); });
  if(admission.code != Code::ok)
    std::cerr << "save admission " << static_cast<int>(admission.code) << " / " << static_cast<int>(admission.history.code) << " "
              << admission.history.diagnostic << '\n';
  check(admission.code == Code::ok);
  auto pending = writer.view();
  check(pending.sequence == old.sequence && pending.cursor.table == old.cursor.table && pending.cursor.keys == old.cursor.keys);
  check(memory.write([&](b::ColdMemory& state) { return writer.begin_save(state, "resident_checkpoint"); }).code == Code::busy);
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
  state.cut = std::make_unique<h::CutAuthority>(h::OwnerStamp{"private-incarnation", "empty-cut"});
  return state;
}
void text_turn(b::ColdMemory& state, std::string id, std::string metadata = "{}") {
  auto opening = state.records->prepare_opening(
      id, {"{}", h::IngressText{id + "-user", "private question", std::move(metadata), "user_request"}, "2026-12-07T00:00:00+00:00", std::string{}}, false);
  check(opening.changed && bool(opening.outcome) && bool(state.records->publish(opening.ticket)));
  ir::Response response;
  response.message = {ir::Role::assistant, {ir::Text{"private answer"}}, id + "-assistant"};
  response.finish_reason = ir::Finish::stop;
  auto ref = ir::NativeValues::seal_response(std::move(response));
  check(std::holds_alternative<ir::ResponseRef>(ref));
  auto accepted = state.records->stream_response(id, std::get<ir::ResponseRef>(std::move(ref)), false, "2026-12-07T00:00:01+00:00");
  check(bool(accepted.outcome));
  auto closed = state.records->prepare_record_action(id, h::CloseAction{h::CloseKind::settle}, false);
  check(closed.changed && bool(closed.outcome) && bool(state.records->publish(closed.ticket)));
}
void epoch(b::ColdMemory& state, std::uint64_t value) {
  p::memory_metadata::WriteQuery input;
  input.context_epoch = value;
  auto result = state.metadata->apply({p::memory_metadata::MutationKind::epoch, std::move(input), ""});
  check(result.code == p::memory_metadata::Code::ok);
}
int main() {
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
    check(memory.write([&](b::ColdMemory& state) { return writer.begin_save(state, "resident_checkpoint"); }).code == Code::unobserved);
    auto absent = restore(writer);
    check(absent.code == b::ColdRestoreCode::absent && writer.view().sequence == 0 && !absent.memory);
    memory.write([](b::ColdMemory& state) {
      text_turn(state, "first");
      auto current = state.cut->read();
      check(current.status == h::Status::ok && current.stamp);
      auto next = *current.stamp;
      next.cut_id = "first-cut";
      next.whole = 1;
      next.revision = 1;
      auto prepared = state.cut->prepare(h::Change::promote, *current.stamp, next);
      check(prepared.status == h::Status::ok && state.cut->publish(prepared.ticket).status == h::Status::ok);
      check(state.cut->open_run("private-abandoned-run", next) == h::Status::ok);
      check(state.cut->ready_run("private-abandoned-run", "private-candidate") == h::Status::ok);
      epoch(state, 8);
      return true;
    });
    auto first = save(writer, memory);
    check(first.transport.ok() && first.reply.failure.ok() && first.reply.changed && first.reply.sequence == 1);
    auto baseline = writer.view();
    check(baseline.sequence == 1 && baseline.cursor.table && baseline.cursor.keys.size() == 1);
    memory.write([](b::ColdMemory& state) {
      text_turn(state, "second");
      epoch(state, 9);
      return true;
    });
    auto delta = save(writer, memory);
    check(delta.transport.ok() && delta.reply.failure.ok() && delta.reply.changed && delta.reply.sequence == 2);
    auto incremental = writer.view();
    check(incremental.sequence == 2 && incremental.cursor.table == baseline.cursor.table && incremental.cursor.keys.size() == 2 &&
          incremental.cursor.keys.front() == baseline.cursor.keys.front());
    auto noop = save(writer, memory);
    check(noop.transport.ok() && noop.reply.failure.ok() && !noop.reply.changed && noop.reply.sequence == 2);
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
    check(payload["l1_turns"].size() == 2 && payload["context_epoch"] == 9 && payload["history_root"]["abandoned_run"]["phase"] == "ready" &&
          payload["history_root"]["abandoned_run"]["run_id"] == "private-abandoned-run");
  }
  {
    auto key = p::runtime_key::resolve(directory, p::runtime_key::Policy::require_existing);
    check(key.failure.ok() && key.key);
    b::MemoryCheckpoint writer(directory, std::move(*key.key), descriptors());
    auto restored = restore(writer);
    check(restored.code == b::ColdRestoreCode::prepared && restored.memory && writer.view().sequence == 2 && !writer.view().cursor.table);
    e::OwnerCell<b::ColdMemory> memory(std::move(*restored.memory));
    memory.read([](b::ColdMemory const& state) {
      auto facts = state.cut->checkpoint_facts();
      check(facts.status == h::Status::ok && facts.stamp == h::OwnerStamp{"private-incarnation", "first-cut", 1, 0, 1, 0} && !facts.abandoned);
      check(state.metadata->read().context_epoch == 9 && state.records->index().keys.size() == 2);
      return true;
    });
    // A second authentic writer advances the head. The first cannot
    // overwrite using its stale observation or retry it automatically.
    auto other_key = p::runtime_key::resolve(directory, p::runtime_key::Policy::require_existing);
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
    check(stale.transport.ok() && stale.reply.failure.code == p::Code::stale && stale.reply.failure.extent == p::Extent::not_applied);
    check(!writer.view().sequence && !writer.view().cursor.table);
    check(memory.write([&](b::ColdMemory& state) { return writer.begin_save(state, "resident_checkpoint"); }).code == Code::unobserved);
    auto current = restore(writer);
    check(current.code == b::ColdRestoreCode::prepared && current.memory && writer.view().sequence == 3 &&
          current.memory->metadata->read().context_epoch == 10);
    check(memory.write([&](b::ColdMemory& state) { return writer.begin_save(state, "resident_checkpoint"); }).code == Code::graph_mismatch);
    // The existing result protection owner has not been attached to this
    // independent Memory-only graph. Do not drop or dereference any ref.
    e::OwnerCell<b::ColdMemory> with_ref(std::move(*current.memory));
    with_ref.write([](b::ColdMemory& state) {
      text_turn(state, "reference", R"({"result_snapshots":[{"snapshot_id":"fixture","path":"never-opened","digest":"fixture","size_bytes":1}]})");
      return true;
    });
    auto refused = with_ref.write([&](b::ColdMemory& state) { return writer.begin_save(state, "resident_checkpoint"); });
    check(refused.code == Code::reference_owner && !refused.ticket && writer.view().sequence == 3);
    check(writer.close().ok());
  }
  auto final = b::read_cold_restore(directory, descriptors());
  check(final.code == b::ColdRestoreCode::prepared && final.sequence == 3 && final.memory && final.memory->metadata->read().context_epoch == 10 &&
        final.memory->records->index().keys.size() == 2);
  std::filesystem::remove_all(directory, error);
  check(!error);
}
