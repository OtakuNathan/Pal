#include "../../../experiments/native_core/bootstrap/dialogue.hpp"
#include "../../../experiments/native_core/persistence/runtime_key.hpp"
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <source_location>
#include <thread>
#include <poll.h>
#include <uv.h>

namespace b = pal::native_v1::bootstrap;
namespace m = pal::native_v1::model;
namespace p = pal::native_v1::persistence;
namespace pr = pal::native_v1::prompt;
namespace h = pal::native_v1::history;
namespace ir = pal::native_v1::ir;
void check(bool ok, std::source_location where = std::source_location::current()) {
  if(!ok) {
    std::cerr << "native dialogue failed at " << where.line() << '\n';
    std::abort();
  }
}
template <class T, class V> T take(V value) {
  check(std::holds_alternative<T>(value));
  return std::get<T>(std::move(value));
}
b::ColdRestoreInput descriptors() { return {{"pal:resident", {{"memory", "6", {"6"}, 100}}, p::manifest::Mode::compile, {}, {}}, {"openai_completion"}, ""}; }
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
std::uint64_t configure(b::DialogueOwner& owner) {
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
  auto configured = take<m::HostCatalogReceipt>(owner.configure({0, {std::move(endpoint)}}));
  check(configured.code == m::HostCatalogCode::ok);
  return configured.generation;
}
b::DialogueInput input(b::DialogueOwner& owner, m::MountInput config, std::uint64_t generation, std::string id, std::string text, bool stream) {
  auto observed = take<pr::EpochObservation>(owner.epoch());
  auto body = observed.cold() ? std::optional<std::string>{"native fixed prompt"} : std::nullopt;
  std::vector<pr::EpochContribution> contributions{
      {{"identity", "system", "", "", 0, 0, true, false, false}, {"private.identity", "", false, false}, std::move(body), {}}};
  m::HostGenerationPolicyQuery policy{
      "endpoint", digest, generation, {64, {}, {}, {}, ir::ThinkingSelection::lowest_supported, {m::policy::Configured::selected, {}}}, {}, false, ""};
  ir::Policy surface;
  surface.tool_choice = "none";
  return {id,
          id + "-user",
          std::move(text),
          "2026-12-07T00:00:00+00:00",
          id + "-assistant",
          "private-continuity",
          std::move(observed),
          std::move(contributions),
          pr::RuntimePlacement::history,
          std::move(policy),
          {std::move(surface), "offline", "pal:resident", "", ""},
          {0, 0, 0, 16, 0, 0, false, false, false, true},
          std::move(config),
          3000,
          stream};
}
// Only a libuv consumer of the dialogue port. All business transitions,
// model receipts, History publication and durable closure live in the
// actual library, not in this fixture.
class Consumer {
  uv_loop_t loop_{};
  struct Waiter {
    b::DialogueOwner* owner;
    b::DialogueWait waiting;
    std::optional<b::DialogueStep> result;
  };

public:
  Consumer() { check(uv_loop_init(&loop_) == 0); }
  ~Consumer() { check(uv_loop_close(&loop_) == 0); }
  b::DialogueStep next(b::DialogueOwner& owner, b::DialogueWait wait) {
    check(wait.fd >= 0);
    auto stale = wait.ticket;
    ++stale.sequence;
    check(take<b::DialogueFault>(owner.advance(stale)).code == b::DialogueCode::stale);
    check(!owner.close().closed && take<b::DialogueFault>(owner.epoch()).code == b::DialogueCode::busy);
    if(wait.ticket.operation == b::DialogueOperation::restore || wait.ticket.operation == b::DialogueOperation::save) {
      auto stopped = owner.stop(wait.ticket);
      check(stopped && stopped->code == b::DialogueCode::busy);
    }
    uv_poll_t watch{};
    Waiter pending{&owner, wait};
    check(uv_poll_init(&loop_, &watch, wait.fd) == 0);
    watch.data = &pending;
    check(uv_poll_start(&watch, UV_READABLE, [](uv_poll_t* handle, int status, int) {
            check(status == 0);
            auto* state = static_cast<Waiter*>(handle->data);
            auto step = state->owner->advance(state->waiting.ticket);
            if(auto* still = std::get_if<b::DialogueWait>(&step); still && still->ticket == state->waiting.ticket) return;
            state->result.emplace(std::move(step));
            check(uv_poll_stop(handle) == 0);
            uv_close(reinterpret_cast<uv_handle_t*>(handle), nullptr);
          }) == 0);
    uv_run(&loop_, UV_RUN_DEFAULT);
    check(pending.result.has_value());
    check(take<b::DialogueFault>(owner.advance(wait.ticket)).code == b::DialogueCode::stale);
    return std::move(*pending.result);
  }
  b::DialogueStep finish(b::DialogueOwner& owner, b::DialogueStep step, std::string* preview = nullptr, bool stop_after_open = false) {
    bool stopped = false;
    for(unsigned i = 0; i < 1000; ++i) {
      auto* waiting = std::get_if<b::DialogueWait>(&step);
      if(!waiting) return step;
      if(stop_after_open && !stopped && waiting->ticket.operation == b::DialogueOperation::open) {
        check(!owner.stop(waiting->ticket));
        stopped = true;
      }
      if(preview && waiting->delta) *preview += waiting->delta->text;
      step = next(owner, *waiting);
    }
    std::abort();
  }
};
void successful(b::DialogueTurn value, std::uint64_t sequence, std::string expected) {
  if(value.failure || value.cleanup || value.persistence) {
    std::cerr << "dialogue failure " << (value.failure ? static_cast<int>(value.failure->code) : -1) << " "
              << (value.cleanup ? static_cast<int>(value.cleanup->code) : -1) << " " << (value.persistence ? static_cast<int>(value.persistence->code) : -1)
              << '\n';
  }
  check(!value.failure && !value.cleanup && !value.persistence && !value.cancelled && value.memory_closed && value.joined && !value.outstanding_stream &&
        value.extent == m::Extent::submitted && value.checkpoint && value.checkpoint->sequence == sequence && value.response);
  check(std::get<ir::Text>(value.response->message.parts.front()).text == expected);
}
void rejected(b::DialogueTurn value, std::uint64_t sequence, bool cancelled, m::Extent extent) {
  check(!value.cleanup && !value.persistence && !value.response && value.memory_closed && value.cancelled == cancelled && value.extent == extent &&
        value.checkpoint && value.checkpoint->sequence == sequence && !value.outstanding_stream);
  if(!cancelled) check(bool(value.failure));
}
// Write an independent, actual authenticated journal head for the cold
// refusal and concurrent-writer tests. This is private fixture setup.
void private_head(std::string directory, bool active) {
  auto key = p::runtime_key::resolve(directory, p::runtime_key::Policy::require_existing);
  check(key.failure.ok() && key.key);
  b::MemoryCheckpoint writer(directory, std::move(*key.key), descriptors());
  auto wait = [](b::MemoryCheckpointAdmission receipt) {
    check(receipt.code == b::MemoryCheckpointCode::ok && receipt.fd >= 0);
    pollfd poller{receipt.fd, POLLIN, 0};
    check(::poll(&poller, 1, 3000) == 1);
  };
  auto read = writer.begin_restore();
  wait(read);
  auto detail = writer.take_restore(read.ticket);
  check(detail.ready && detail.transport.ok() && detail.recovery && detail.recovery->code == b::ColdRestoreCode::absent);
  auto memory = take<std::unique_ptr<b::ColdMemory>>(b::empty_memory());
  if(active) {
    auto opening = memory->records->prepare_opening(
        "unfinished", {"{}", h::IngressText{"unfinished-user", "private unfinished", "{}", "user_request"}, {}, std::string{}}, false);
    check(opening.changed && bool(opening.outcome) && bool(memory->records->publish(opening.ticket)));
  }
  auto saved = writer.begin_save(*memory, "resident_checkpoint");
  wait(saved);
  auto joined = writer.take_save(saved.ticket);
  check(joined.ready && joined.transport.ok() && joined.reply.failure.ok() && joined.reply.sequence == 1 && writer.close().ok());
}
int main(int argc, char** argv) {
  bool active_fixture = argc == 2 && std::string_view(argv[1]) == "--active-restore";
  check(active_fixture || argc == 4);
  auto mode = active_fixture ? std::string_view("active") : std::string_view(argv[3]);
  bool stream = mode == "stream";
  bool failures = mode == "failures";
  std::error_code ec;
  auto directory = (std::filesystem::temp_directory_path(ec) / "pal-native-dialogue-XXXXXX").string();
  check(!ec && ::mkdtemp(directory.data()));
  Consumer consumer;
  if(active_fixture) {
    auto created = p::runtime_key::resolve(directory, p::runtime_key::Policy::create_if_pristine);
    check(created.failure.ok() && created.key);
    private_head(directory, true);
    b::DialogueOwner owner(directory, std::move(*created.key), descriptors(), 4);
    auto rejected = take<b::DialogueFault>(consumer.finish(owner, owner.start()));
    check(rejected.code == b::DialogueCode::active_history && owner.close().closed);
    auto original = b::read_cold_restore(directory, descriptors());
    check(original.code == b::ColdRestoreCode::prepared && original.sequence == 1 && original.memory && original.memory->records->is_active("unfinished").seen);
    std::filesystem::remove_all(directory, ec);
    check(!ec);
    return 0;
  }
  if(mode == "storage-conflict") {
    auto key = p::runtime_key::resolve(directory, p::runtime_key::Policy::create_if_pristine);
    check(key.failure.ok() && key.key);
    b::DialogueOwner owner(directory, std::move(*key.key), descriptors(), 4);
    check(take<b::DialogueStarted>(consumer.finish(owner, owner.start())).sequence == 0);
    auto generation = configure(owner);
    private_head(directory, false);
    auto value =
        take<b::DialogueTurn>(consumer.finish(owner, owner.begin(input(owner, mount(argv[1], argv[2]), generation, "first", "first question", false))));
    check(value.memory_closed && value.response && value.joined && !value.failure && !value.cleanup && !value.checkpoint && value.persistence &&
          std::get<p::Failure>(value.persistence->evidence).code == p::Code::stale &&
          std::get<p::Failure>(value.persistence->evidence).extent == p::Extent::not_applied);
    check(take<b::DialogueFault>(owner.epoch()).code == b::DialogueCode::busy && owner.close().closed);
    auto original = b::read_cold_restore(directory, descriptors());
    check(original.code == b::ColdRestoreCode::prepared && original.sequence == 1 && original.memory && original.memory->records->index().keys.empty());
    std::filesystem::remove_all(directory, ec);
    check(!ec);
    std::cout << "native dialogue lifecycle passed\n";
    return 0;
  }
  std::uint64_t sequence = 0;
  {
    auto key = p::runtime_key::resolve(directory, p::runtime_key::Policy::create_if_pristine);
    check(key.failure.ok() && key.key);
    b::DialogueOwner owner(directory, std::move(*key.key), descriptors(), 4);
    auto start = take<b::DialogueWait>(owner.start());
    auto foreign = start.ticket;
    ++foreign.session;
    check(take<b::DialogueFault>(owner.advance(foreign)).code == b::DialogueCode::stale);
    std::thread other([&] { check(take<b::DialogueFault>(owner.advance(start.ticket)).code == b::DialogueCode::wrong_owner); });
    other.join();
    auto started = take<b::DialogueStarted>(consumer.finish(owner, start));
    check(!started.restored && started.sequence == 0);
    auto generation = configure(owner);
    auto config = mount(argv[1], argv[2]);
    if(failures) {
      auto bad = input(owner, config, generation, "stale", "stale catalogue", false);
      bad.policy.digest = std::string(64, 'b');
      rejected(take<b::DialogueTurn>(consumer.finish(owner, owner.begin(std::move(bad)))), ++sequence, false, m::Extent::not_submitted);
      auto cancel = take<b::DialogueWait>(owner.begin(input(owner, config, generation, "cancel-before", "cancel before", false)));
      check(!owner.stop(cancel.ticket));
      rejected(take<b::DialogueTurn>(consumer.finish(owner, cancel)), ++sequence, true, m::Extent::not_submitted);
      auto failed = take<b::DialogueTurn>(consumer.finish(owner, owner.begin(input(owner, config, generation, "provider-fail", "provider failure", false))));
      check(failed.failure && std::holds_alternative<m::Failure>(failed.failure->evidence) &&
            std::get<m::Failure>(failed.failure->evidence).kind == m::FailureKind::provider);
      rejected(std::move(failed), ++sequence, false, m::Extent::submitted);
      auto unsupported =
          take<b::DialogueTurn>(consumer.finish(owner, owner.begin(input(owner, config, generation, "unsupported", "unsupported response", false))));
      rejected(std::move(unsupported), ++sequence, false, m::Extent::submitted);
      auto stop =
          take<b::DialogueTurn>(consumer.finish(owner, owner.begin(input(owner, config, generation, "cancel-after", "cancel after", false)), nullptr, true));
      rejected(std::move(stop), ++sequence, true, m::Extent::submitted);
    }
    auto outdated = input(owner, config, generation, "old-epoch", "must not be sent", stream);
    auto first = take<b::DialogueWait>(owner.begin(input(owner, config, generation, "first", "first question", stream)));
    check(first.ticket.operation == b::DialogueOperation::prepare);
    auto clarified = take<b::DialogueClarified>(
        owner.clarify(first.ticket, {{"clarification-one", "private clarification", "2026-12-07T00:00:01+00:00"}}, "2026-12-07T00:00:01+00:00"));
    check(clarified.changed);
    std::string preview;
    successful(take<b::DialogueTurn>(consumer.finish(owner, first, &preview)), ++sequence, "private first answer");
    if(stream) check(preview == "private first answer");
    // The first cold pin supersedes the previously observed absent epoch.
    // In the failure fixture the pin already exists; explicitly alter the
    // observation rather than pretending a warm pin changed.
    if(failures) outdated.epoch.preamble = {};
    check(take<b::DialogueFault>(owner.begin(std::move(outdated))).code == b::DialogueCode::stale);
    auto duplicate = take<b::DialogueTurn>(consumer.finish(owner, owner.begin(input(owner, config, generation, "first", "duplicate", stream))));
    check(duplicate.failure && !duplicate.memory_closed && !duplicate.checkpoint && duplicate.extent == m::Extent::not_submitted);
    check(owner.close().closed && owner.close().closed);
  }
  {
    auto key = p::runtime_key::resolve(directory, p::runtime_key::Policy::require_existing);
    check(key.failure.ok() && key.key);
    b::DialogueOwner owner(directory, std::move(*key.key), descriptors(), 4);
    auto started = take<b::DialogueStarted>(consumer.finish(owner, owner.start()));
    check(started.restored && started.sequence == sequence && !take<pr::EpochObservation>(owner.epoch()).cold());
    auto generation = configure(owner);
    successful(
        take<b::DialogueTurn>(consumer.finish(owner, owner.begin(input(owner, mount(argv[1], argv[2]), generation, "second", "second question", stream)))),
        ++sequence, "private second answer");
    check(owner.close().closed);
  }
  auto final = b::read_cold_restore(directory, descriptors());
  check(final.code == b::ColdRestoreCode::prepared && final.memory && final.sequence == sequence && final.memory->records->index().keys.size() == sequence);
  auto cut = final.memory->cut->read();
  check(cut.status == h::Status::ok && cut.stamp && cut.stamp->whole == sequence && cut.stamp->generation == 0);
  std::filesystem::remove_all(directory, ec);
  check(!ec);
  std::cout << "native dialogue lifecycle passed\n";
}
