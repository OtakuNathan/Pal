#ifdef PAL_NATIVE_TEST_TEXT_PORTAL
#include <utility>
#include <Python.h>
#include "python_human_queue.hpp"
#include "text_exchange.hpp"
#endif
#include "../../../src/bootstrap/dialogue.hpp"
#include "../../../src/model/compact_admission.hpp"
#ifdef PAL_NATIVE_TEST_TEXT_EFFECTS
#include "../../../src/bootstrap/dialogue_effects.hpp"
#endif
#include "../../../src/checklist/owner.hpp"
#include "../../../src/bootstrap/dialogue_session.hpp"
#include "../../../src/bootstrap/dialogue_host.hpp"
#include "../../../src/bootstrap/semantic_compact.hpp"
#include "pal_native/model_host_port.hpp"
#include "../../../src/persistence/runtime_key.hpp"
#include "../../../src/persistence/snapshot_cleanup_journal.hpp"
#include <cstdlib>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <source_location>
#include <thread>
#include <poll.h>
#include <sys/wait.h>
#include <unistd.h>
#include <sqlite3.h>
#include <uv.h>

namespace b = pal::native_v1::bootstrap;
namespace c = pal::native_v1::checklist;
namespace m = pal::native_v1::model;
namespace p = pal::native_v1::persistence;
namespace pr = pal::native_v1::prompt;
namespace h = pal::native_v1::history;
namespace ir = pal::native_v1::ir;
void check(bool ok, std::source_location where = std::source_location::current()) {
    if (!ok) {
        std::cerr << "native dialogue failed at " << where.line() << '\n';
        std::abort();
    }
}
template <class T, class V>
T take(V value, std::source_location where = std::source_location::current()) {
    check(std::holds_alternative<T>(value), where);
    return std::get<T>(std::move(value));
}
b::ColdRestoreInput descriptors() {
    return {{"pal:resident", {{"memory", "6", {"6"}, 100}}, p::manifest::Mode::compile, {}, {}},
            {"openai_completion"},
            ""};
}
b::ColdRestoreInput passive_descriptors() {
    auto value = descriptors();
    value.descriptors.current.push_back({"checklist", "1", {"1"}, 150});
    return value;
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
m::HostAccessSelection access(m::MountInput const& mount) {
    return {mount.assembly_image,
            {mount.endpoint_id, mount.model_id, mount.base_url, mount.shape, "local_provider_auth",
             "http", "", ""}};
}
const std::string digest(64, 'a');
std::uint64_t configure(b::DialogueOwner& owner, m::MountInput config, bool vision = false) {
    m::HostEndpointFacts endpoint{"endpoint", digest, "fixture-origin"};
    endpoint.replay_policy = m::replay::Policy{
        {"openai_completion", "endpoint", "offline"},
        endpoint.replay_origin,
        {},
        {},
        {},
        false,
        {},
        m::replay::HistoryAdmission{vision, false, false, false, false, false, false, false}};
    endpoint.replay_policy->accepted.insert(endpoint.replay_policy->target);
    endpoint.declared_levels = {"off"};
    endpoint.replay_policy->levels.insert("off");
    endpoint.generation_rules =
        m::HostGenerationRules{64, {}, std::vector<std::string>{"off"}, "off"};
    endpoint.budget_rules = m::HostBudgetRules{4096, 4096, 4096, 4096, false};
    endpoint.supports_vision = vision;
    if (vision)
        config.options = R"({"vision":true})";
    endpoint.recovery_rules = m::HostRecoveryRules{false, 0, 0, 0};
    auto missing = take<m::HostCatalogReceipt>(owner.configure({0, {endpoint}}));
    check(missing.code == m::HostCatalogCode::invalid && missing.generation == 0 &&
          missing.refused == "endpoint");
    endpoint.access = access(config);
    endpoint.mount.emplace(std::move(config));
    auto configured = take<m::HostCatalogReceipt>(owner.configure({0, {std::move(endpoint)}}));
    check(configured.code == m::HostCatalogCode::ok);
    return configured.generation;
}
b::DialogueInput input(b::DialogueOwner& owner, std::uint64_t generation, std::string id,
                       std::string text, bool stream) {
    auto observed = take<pr::EpochObservation>(owner.epoch());
    auto body = observed.cold() ? std::optional<std::string>{"native fixed prompt"} : std::nullopt;
    std::vector<pr::EpochContribution> contributions{
        {{"identity", "system", "", "", 0, 0, true, false, false},
         {"private.identity", "", false, false},
         std::move(body),
         {}}};
    m::HostGenerationPolicyQuery policy{"endpoint",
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
            {std::move(surface), "", "pal:resident", "", ""},
            {0, 0, 0, 16, 0, 0, false, false, false, true},
            3000,
            stream};
}
// Only a libuv consumer of the dialogue port. All business transitions,
// model receipts, History publication and durable closure live in the
// actual library, not in this fixture.
int wait_identity_fixture(int fd) {
    pollfd waiter{fd, POLLIN, 0};
    int status;
    do {
        status = ::poll(&waiter, 1, 5000);
    } while (status < 0 && errno == EINTR);
    if (status > 0 && (waiter.revents & (POLLIN | POLLHUP)))
        return 0;
    return status == 0 ? ETIMEDOUT : status < 0 ? errno : EIO;
}
// The fixture can either explicitly inspect a boundary, or follow the
// same ordinary sequence as the actual local human consumer.
b::DialogueStep consume_boundaries(b::DialogueOwner& owner, b::DialogueStep step) {
    for (;;) {
        if (auto* opened = std::get_if<b::DialogueOpened>(&step))
            step = owner.preflight(opened->ticket);
        else if (auto* prepared = std::get_if<b::DialoguePrepared>(&step))
            step = owner.submit(prepared->ticket);
        else if (auto* draft = std::get_if<b::DialogueDraft>(&step))
            step = owner.accept(draft->ticket);
        else if (auto* closing = std::get_if<b::DialogueCloseReady>(&step))
            step = owner.close_turn(closing->ticket);
        else
            return step;
    }
}
class Consumer {
    uv_loop_t loop_{};
    struct Waiter {
        b::DialogueOwner* owner;
        b::DialogueWait waiting;
        std::optional<b::DialogueStep> result;
    };

  public:
    Consumer() {
        check(uv_loop_init(&loop_) == 0);
    }
    ~Consumer() {
        check(uv_loop_close(&loop_) == 0);
    }
    b::DialogueStep next(b::DialogueOwner& owner, b::DialogueWait wait) {
        check(wait.fd >= 0);
        auto stale = wait.ticket;
        ++stale.sequence;
        check(take<b::DialogueFault>(owner.advance(stale)).code == b::DialogueCode::stale);
        check(!owner.close().closed);
        if (owner.side_waiting(wait.ticket, wait.fd))
            check(std::holds_alternative<pr::EpochObservation>(owner.epoch()));
        else
            check(take<b::DialogueFault>(owner.epoch()).code == b::DialogueCode::busy);
        if (wait.ticket.operation == b::DialogueOperation::restore ||
            wait.ticket.operation == b::DialogueOperation::save) {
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
                  if (auto* still = std::get_if<b::DialogueWait>(&step);
                      still && still->ticket == state->waiting.ticket)
                      return;
                  state->result.emplace(std::move(step));
                  check(uv_poll_stop(handle) == 0);
                  uv_close(reinterpret_cast<uv_handle_t*>(handle), nullptr);
              }) == 0);
        uv_run(&loop_, UV_RUN_DEFAULT);
        check(pending.result.has_value());
        check(take<b::DialogueFault>(owner.advance(wait.ticket)).code == b::DialogueCode::stale);
        return std::move(*pending.result);
    }
    b::DialoguePrepared prepare(b::DialogueOwner& owner, b::DialogueStep step) {
        for (unsigned i = 0; i < 1000; ++i) {
            if (auto* opened = std::get_if<b::DialogueOpened>(&step)) {
                step = owner.preflight(opened->ticket);
                continue;
            }
            if (auto* prepared = std::get_if<b::DialoguePrepared>(&step))
                return *prepared;
            auto waiting = take<b::DialogueWait>(std::move(step));
            check(waiting.ticket.operation == b::DialogueOperation::prepare);
            step = next(owner, std::move(waiting));
        }
        std::abort();
    }
    b::DialogueDraft draft(b::DialogueOwner& owner, b::DialogueStep step,
                           std::string* preview = nullptr) {
        for (unsigned i = 0; i < 1000; ++i) {
            if (auto* opened = std::get_if<b::DialogueOpened>(&step)) {
                step = owner.preflight(opened->ticket);
                continue;
            }
            if (auto* prepared = std::get_if<b::DialoguePrepared>(&step)) {
                step = owner.submit(prepared->ticket);
                continue;
            }
            if (auto* draft = std::get_if<b::DialogueDraft>(&step))
                return *draft;
            auto waiting = take<b::DialogueWait>(std::move(step));
            if (preview && waiting.delta)
                *preview += waiting.delta->text;
            step = next(owner, std::move(waiting));
        }
        std::abort();
    }
    b::DialogueStep finish(b::DialogueOwner* owner, b::DialogueStep step,
                           std::string* preview = nullptr, bool stop_after_open = false) {
        bool stopped = false;
        for (unsigned i = 0; i < 1000; ++i) {
            step = consume_boundaries(*owner, std::move(step));
            auto* waiting = std::get_if<b::DialogueWait>(&step);
            if (!waiting)
                return step;
            if (stop_after_open && !stopped &&
                waiting->ticket.operation == b::DialogueOperation::open) {
                check(!owner->stop(waiting->ticket));
                stopped = true;
            }
            if (preview && waiting->delta)
                *preview += waiting->delta->text;
            step = next(*owner, *waiting);
        }
        std::abort();
    }
};
void successful(b::DialogueTurn value, std::uint64_t sequence, std::string expected) {
    if (value.failure || value.cleanup || value.persistence) {
        std::cerr << "dialogue failure " << value.turn << " "
                  << (value.failure ? static_cast<int>(value.failure->code) : -1) << " "
                  << (value.cleanup ? static_cast<int>(value.cleanup->code) : -1) << " "
                  << (value.persistence ? static_cast<int>(value.persistence->code) : -1) << '\n';
        if (value.failure) {
            if (auto* primary = std::get_if<m::Failure>(&value.failure->evidence))
                std::cerr << "model " << static_cast<int>(primary->kind) << " "
                          << primary->diagnostic << '\n';
            if (auto* prepared = std::get_if<m::HostCataloguePrepared>(&value.failure->evidence)) {
                std::cerr << "prepare " << static_cast<int>(prepared->admission.code) << " policy "
                          << static_cast<int>(prepared->admission.result.decision.code)
                          << " storage " << static_cast<int>(prepared->admission.storage.code)
                          << '\n';
                if (prepared->prepared) {
                    auto const& plan = prepared->prepared->budget.count.plan;
                    std::cerr << "budget " << static_cast<int>(plan.measured.code) << " "
                              << plan.measured.diagnostic << '\n';
                }
                if (prepared->failure)
                    std::cerr << prepared->failure->diagnostic << '\n';
            }
        }
    }
    check(!value.failure && !value.cleanup && !value.persistence && !value.cancelled &&
          value.memory_closed && value.history_accepted && value.joined &&
          !value.outstanding_stream && value.extent == m::Extent::submitted && value.checkpoint &&
          value.checkpoint->sequence == sequence && value.response);
    check(std::get<ir::Text>(value.response->message.parts.front()).text == expected);
}
void rejected(b::DialogueTurn value, std::uint64_t sequence, bool cancelled, m::Extent extent) {
    check(!value.cleanup && !value.persistence && !value.response && !value.history_accepted &&
          value.memory_closed && value.cancelled == cancelled && value.extent == extent &&
          value.checkpoint && value.checkpoint->sequence == sequence && !value.outstanding_stream);
    if (!cancelled)
        check(bool(value.failure));
}
// Write an independent, actual authenticated journal head for the cold
// refusal and concurrent-writer tests. This is private fixture setup.
void private_head(std::string directory, bool active, bool checklist = false,
                  bool malformed = false) {
    auto key = p::runtime_key::resolve(directory, p::runtime_key::Policy::require_existing);
    check(key.failure.ok() && key.key);
    b::MemoryCheckpoint writer(directory, std::move(*key.key),
                               checklist ? passive_descriptors() : descriptors());
    auto wait = [](b::MemoryCheckpointAdmission receipt) {
        check(receipt.code == b::MemoryCheckpointCode::ok && receipt.fd >= 0);
        pollfd poller{receipt.fd, POLLIN, 0};
        check(::poll(&poller, 1, 3000) == 1);
    };
    auto read = writer.begin_restore();
    wait(read);
    auto detail = writer.take_restore(read.ticket);
    check(detail.ready && detail.transport.ok() && detail.recovery &&
          detail.recovery->code == b::ColdRestoreCode::absent);
    auto memory = take<std::unique_ptr<b::ColdMemory>>(b::empty_memory());
    if (active) {
        auto opening = memory->records->prepare_opening(
            "unfinished",
            {"{}",
             h::IngressText{"unfinished-user", "private unfinished", "{}", "user_request"},
             {},
             std::string{}},
            false);
        check(opening.changed && bool(opening.outcome) &&
              bool(memory->records->publish(opening.ticket)));
    }
    std::vector<p::ModuleContribution> modules;
    if (checklist) {
        if (malformed) {
            // Authenticated envelope with an object that is not a valid Checklist.
            auto packed = p::encode_value(p::Json{{"plan", p::Json::array()}});
            check(packed.failure.ok());
            modules.push_back({"checklist", "1", {std::move(packed.value)}});
        } else {
            c::Owner notes;
            check(take<c::Snapshot>(notes.replace({{"private checklist note", "pending"},
                                                   {"second note", "in_progress"},
                                                   {"completed private note", "completed"}}))
                      .active);
            modules.push_back(take<p::ModuleContribution>(notes.capture()));
        }
    }
    auto saved = writer.begin_save(&*memory, "resident_checkpoint", std::move(modules));
    wait(saved);
    auto joined = writer.take_save(saved.ticket);
    check(joined.ready && joined.transport.ok() && joined.reply.failure.ok() &&
          joined.reply.sequence == 1 && writer.close().ok());
}
void verify_passive(std::string directory, std::uint64_t sequence, bool empty = false) {
    auto result = b::read_cold_restore(std::move(directory), passive_descriptors());
    check(result.code == b::ColdRestoreCode::prepared && result.sequence == sequence &&
          !result.upgraded && result.persisted_cut);
    auto packed = p::decode_value(std::move(result.module_shell));
    check(packed.failure.ok());
    check(packed.value["modules"].contains("checklist"));
    auto const& record = packed.value["modules"]["checklist"];
    check(record["schema_version"] == "1" && record["payload"].contains("plan"));
    auto plan = record["payload"]["plan"];
    if (empty)
        check(plan.is_null());
    else
        check(plan ==
              p::Json::array({{{"step", "private checklist note"}, {"status", "pending"}},
                              {{"step", "second note"}, {"status", "in_progress"}},
                              {{"step", "completed private note"}, {"status", "completed"}}}));
}
// The SQLite database is a private fixture using the original schema.
// All production reads/writes are performed by the native model owner.
void database_statement(std::string path, char const* sql, bool create = false) {
    sqlite3* db = nullptr;
    check(sqlite3_open_v2(path.c_str(), &db,
                          SQLITE_OPEN_READWRITE | (create ? SQLITE_OPEN_CREATE : 0),
                          nullptr) == SQLITE_OK);
    check(sqlite3_exec(db, sql, nullptr, nullptr, nullptr) == SQLITE_OK);
    check(sqlite3_close(db) == SQLITE_OK);
}
std::string setting(std::string path, std::string key) {
    sqlite3* db = nullptr;
    check(sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK);
    sqlite3_stmt* statement = nullptr;
    check(sqlite3_prepare_v2(db,
                             "SELECT setting_value FROM pal_runtime_settings WHERE setting_key=?1",
                             -1, &statement, nullptr) == SQLITE_OK);
    check(sqlite3_bind_text(statement, 1, key.c_str(), static_cast<int>(key.size()),
                            SQLITE_TRANSIENT) == SQLITE_OK);
    check(sqlite3_step(statement) == SQLITE_ROW);
    auto* text = reinterpret_cast<char const*>(sqlite3_column_text(statement, 0));
    check(text);
    std::string value(text);
    check(sqlite3_finalize(statement) == SQLITE_OK && sqlite3_close(db) == SQLITE_OK);
    return value;
}
constexpr std::string_view when = "2026-12-07T00:00:00+00:00";
m::HostEndpointFacts facts(std::string id, std::string model, std::string shape, char digest_byte,
                           std::string origin) {
    m::HostEndpointFacts endpoint{id, std::string(64, digest_byte), std::move(origin)};
    endpoint.replay_policy = m::replay::Policy{
        {shape, id, model},
        endpoint.replay_origin,
        {},
        {},
        {},
        false,
        {},
        m::replay::HistoryAdmission{false, false, false, false, false, false, false, false}};
    endpoint.replay_policy->accepted.insert(endpoint.replay_policy->target);
    if (model == "offline-b") {
        endpoint.replay_policy->accepted.insert({"openai_completion", "endpoint-b", "offline-b"});
        endpoint.replay_policy->accepted.insert({"openai_completion", "endpoint-c", "offline-b"});
    }
    endpoint.declared_levels = {"off", "low", "high"};
    endpoint.replay_policy->levels = {"off", "low", "high"};
    endpoint.generation_rules =
        m::HostGenerationRules{64, {}, std::vector<std::string>{"off", "low", "high"}, "off"};
    endpoint.budget_rules = m::HostBudgetRules{4096, 4096, 4096, 4096, false};
    endpoint.supports_vision = false;
    endpoint.recovery_rules = m::HostRecoveryRules{false, 0, 0, 0};
    if (model == "offline-b") {
        auto const& bindings = endpoint.replay_policy->accepted;
        endpoint.public_declaration = m::HostPublicMetadataDeclaration{
            {},
            true,
            {bindings.begin(), bindings.end()},
            ir::Json{{"context_window", "4096"},
                     {"max_output_tokens", "64"},
                     {"max_output_tokens_upper_limit", nullptr},
                     {"supports_streaming", false},
                     {"supports_tools", false},
                     {"supports_vision", false},
                     {"input_modalities", ir::Json::array({"text"})},
                     {"output_modalities", ir::Json::array({"text"})},
                     {"capabilities_wire", R"({"wide":1267650600228229401496703205376})"},
                     {"thinking_levels", endpoint.declared_levels},
                     {"default_thinking_level", "off"},
                     {"direct_projection", true},
                     {"display_name", nullptr},
                     {"provider", "offline"},
                     {"priority", "0"},
                     {"enabled", true},
                     {"transport", "http"}}};
    }
    return endpoint;
}
m::HostCatalogUpdate control_catalog(m::MountInput config, std::uint64_t generation) {
    std::vector<m::HostEndpointFacts> rows{
        facts("endpoint-a", "offline-a", "anthropic_messages", 'a', "fixture-a"),
        facts("endpoint-b", "offline-b", "openai_completion", 'b', "fixture-bc"),
        facts("endpoint-c", "offline-b", "openai_completion", 'c', "fixture-bc")};
    for (auto& row : rows) {
        auto source = config;
        auto const& target = row.replay_policy->target;
        source.endpoint_id = target.endpoint;
        source.model_id = target.model;
        source.shape = target.shape;
        if (target.shape == "anthropic_messages")
            source.image = (std::filesystem::path(config.image).parent_path() /
                            "pal_model_anthropic_messages.so")
                               .string();
        row.access = access(source);
        row.mount.emplace(std::move(source));
    }
    return {generation, std::move(rows)};
}
std::uint64_t configure_controls(b::DialogueOwner& owner, m::MountInput config) {
    auto result =
        take<m::HostCatalogReceipt>(owner.configure(control_catalog(std::move(config), 0)));
    check(result.code == m::HostCatalogCode::ok);
    return result.generation;
}
template <class R, class Input>
R control(Consumer& consumer, b::DialogueOwner& owner, Input input) {
    auto result = take<b::DialogueControlReceipt>(
        consumer.finish(&owner, owner.control(b::DialogueControlInput(std::move(input)))));
    return take<R>(std::move(result.value));
}
b::DialogueInput bound_input(b::DialogueOwner& owner, std::uint64_t generation, char endpoint,
                             std::string id, std::string text) {
    auto result = input(owner, generation, std::move(id), std::move(text), false);
    result.policy.endpoint = std::string("endpoint-") + endpoint;
    result.policy.digest = std::string(64, endpoint);
    return result;
}
b::DialogueSwitchRequest switch_request(b::DialogueOwner& owner, std::uint64_t generation,
                                        char endpoint, std::string level) {
    auto epoch = take<pr::EpochObservation>(owner.epoch());
    auto ep = std::string("endpoint-") + endpoint;
    std::optional<ir::MessageBatch> fixed;
    if (epoch.cold()) {
        ir::Message message{ir::Role::system,
                            {ir::Text{"<identity>\nnative fixed prompt\n</identity>"}},
                            "control-fixed"};
        message.prompt_region = ir::Region::stable_system;
        fixed = take<ir::MessageBatch>(ir::NativeValues::seal_messages({std::move(message)}));
    }
    ir::Policy policy;
    policy.tool_choice = "none";
    return {std::move(ep),
            std::move(level),
            std::string(64, endpoint),
            generation,
            {64,
             {},
             {},
             {},
             ir::ThinkingSelection::configured,
             {m::policy::Configured::unresolved, {}}},
            {std::move(policy), "", "", "", ""},
            {0, 0, 0, 16, 0, 0, false, false, false, true},
            std::move(fixed)};
}
b::DialogueControlReceipt advice(Consumer& consumer, b::DialogueOwner& owner,
                                 std::uint64_t generation, char target, std::string level,
                                 bool expected) {
    auto result = take<b::DialogueControlReceipt>(
        consumer.finish(&owner, owner.control(switch_request(owner, generation, target, level))));
    check(result.target && result.target->endpoint == std::string("endpoint-") + target &&
          result.target->level == level);
    auto const& assessed = std::get<m::HostCatalogueSwitchReceipt>(result.value);
    if (assessed.admission.code != m::HostCatalogCode::ok || !assessed.assessment ||
        assessed.assessment->code != m::budget::Code::ok) {
        std::cerr << "switch advice " << static_cast<int>(assessed.admission.code) << " "
                  << (assessed.assessment ? static_cast<int>(assessed.assessment->code) : -1) << " "
                  << (assessed.assessment ? assessed.assessment->diagnostic : "") << '\n';
    }
    check(assessed.admission.code == m::HostCatalogCode::ok && assessed.assessment &&
          assessed.assessment->code == m::budget::Code::ok &&
          assessed.assessment->advice.fixed_fits &&
          assessed.assessment->advice.compact_required == !expected &&
          result.confirmable == expected && !result.confirmation_refusal);
    return result;
}
void selected(Consumer& consumer, b::DialogueOwner& owner, b::DialogueTicket ticket,
              std::string endpoint, std::string level) {
    auto result = control<m::HostSelectionReceipt>(
        consumer, owner, b::DialogueConfirmSelection{ticket, std::string(when)});
    check(result.code == m::HostSelectionCode::ok && result.access_settled &&
          !result.access_rearmed && result.keepalive_cleared && result.transport_retired &&
          result.settings_committed && result.published && result.setting.view &&
          result.setting.view->active == endpoint && result.setting.view->effort == level);
}
void human_parallel_side(std::string directory, m::MountInput config) {
    Consumer consumer;
    auto db = directory + "/settings.sqlite";
    database_statement(
        db,
        "CREATE TABLE pal_runtime_settings(setting_key TEXT PRIMARY KEY,setting_value TEXT NOT NULL,updated_at TEXT NOT NULL);"
        "INSERT INTO pal_runtime_settings VALUES('active_llm_endpoint_id','endpoint-a','initial');"
        "INSERT INTO pal_runtime_settings VALUES('think_level:endpoint-a','off','initial');",
        true);
    auto recovery = descriptors();
    recovery.replay_shapes.push_back("anthropic_messages");
    {
        auto key = p::runtime_key::resolve(directory, p::runtime_key::Policy::create_if_pristine);
        check(key.failure.ok() && key.key);
        b::DialogueOwner owner(directory, std::move(*key.key), recovery, 4);
        check(take<b::DialogueStarted>(consumer.finish(&owner, owner.start())).sequence == 0);
        auto generation = configure_controls(owner, config);
        check(bool(control<m::settings::Reply>(consumer, owner, m::settings::Configure{db})));
        auto selected = control<m::HostCatalogueSettingsReceipt>(
            consumer, owner, m::HostCatalogueSettingsQuery{generation, false, std::string(when)});
        check(selected.code == m::HostCatalogCode::ok && selected.setting.view &&
              selected.setting.view->active == "endpoint-a");
        b::HumanDialogueSession session({64, 16, 3000, 3000});
        class Joiner final : public b::DialogueJoiner {
            Consumer& consumer_;
            b::HumanDialogueSession& session_;

          public:
            unsigned count = 0;
            Joiner(Consumer& consumer, b::HumanDialogueSession& session)
                : consumer_(consumer), session_(session) {}
            int wait_identity(int fd) override {
                return wait_identity_fixture(fd);
            }
            std::optional<b::DialogueStep> finish(b::DialogueOwner* owner,
                                                  b::DialogueStep step) override {
                return consumer_.finish(owner, std::move(step));
            }
            std::optional<b::DialogueStep>
            finish_text_with_configuration(b::DialogueOwner* owner, b::DialogueStep main,
                                           b::HumanSideIngress* ingress,
                                           b::ConfigurationAccess*) override {
                ++count;
                if (count == 1)
                    return finish(owner, std::move(main));
                main = consume_boundaries(*owner, std::move(main));
                check(take<b::HumanFailed>(session_.consume(owner, this, {"/quit", 1})).stage ==
                      b::HumanError::not_ready);
                check(take<b::HumanFailed>(ingress->begin(owner, {"/btw forbidden same-peer", 1}))
                          .stage == b::HumanError::invalid_input);
                check(
                    take<b::HumanFailed>(ingress->begin(owner, {"/btw missing scope", 0})).stage ==
                    b::HumanError::invalid_input);
                check(take<b::HumanRefused>(ingress->begin(owner, {"/think high", 2})).reason ==
                      b::HumanRefusal::unknown_command);
                check(take<b::HumanRefused>(ingress->begin(owner, {"/btw ", 2})).reason ==
                      b::HumanRefusal::unknown_command);
                auto command =
                    count == 2 ? " /BTW@Pal parallel side question" : "/btw late side question";
                auto side = take<b::DialogueStep>(ingress->begin(owner, {command, 2}));
                check(std::holds_alternative<b::DialogueWait>(side));
                check(take<b::DialogueStatus>(owner->status()).active_turns == 2);
                auto second = take<b::DialogueStep>(ingress->begin(owner, {"/btw second side", 3}));
                check(take<b::DialogueFault>(std::move(second)).code == b::DialogueCode::busy);
                while (std::holds_alternative<b::DialogueWait>(main) ||
                       std::holds_alternative<b::DialogueWait>(side)) {
                    auto* a = std::get_if<b::DialogueWait>(&main);
                    auto* z = std::get_if<b::DialogueWait>(&side);
                    // In the late case do not consume side preparation until the
                    // main record settles. The captured selection must survive.
                    if (count == 3 && a)
                        z = nullptr;
                    pollfd waits[]{{a ? a->fd : -1, POLLIN, 0}, {z ? z->fd : -1, POLLIN, 0}};
                    check(::poll(waits, 2, 10000) > 0);
                    if (a && waits[0].revents) {
                        main = consume_boundaries(*owner, owner->advance(a->ticket));
                    }
                    if (z && waits[1].revents)
                        side = owner->advance(z->ticket);
                }
                auto result = take<b::DialogueTurn>(std::move(side));
                check(result.transient && result.response && result.joined && !result.failure &&
                      !result.cleanup && !result.memory_closed && !result.checkpoint &&
                      !result.outstanding_stream);
                check(std::get<ir::Text>(result.response->message.parts.front()).text ==
                      (count == 2 ? "parallel side answer" : "late side answer"));
                return main;
            }
        } joiner(consumer, session);
        check(session.configure_identity("", "native fixed prompt") &&
              session.initialize_identity(true, &joiner) && session.activate(generation));
        successful(
            take<b::DialogueTurn>(session.consume(&owner, &joiner, {"baseline question", 1})), 1,
            "baseline answer");
        successful(
            take<b::DialogueTurn>(session.consume(&owner, &joiner, {"parallel main question", 1})),
            2, "parallel main answer");
        successful(
            take<b::DialogueTurn>(session.consume(&owner, &joiner, {"late main question", 1})), 3,
            "late main answer");
        auto status = take<b::DialogueStatus>(owner.status());
        check(status.active_turns == 0 && status.usage && status.usage->total.request_count == 5 &&
              status.usage->revision == 6);
        check(joiner.count == 3 && session.close() && owner.close().closed);
    }
    auto restored = b::read_cold_restore(directory, std::move(recovery));
    check(restored.code == b::ColdRestoreCode::prepared && restored.sequence == 3 &&
          restored.memory && restored.memory->records->index().keys.size() == 3);
}

void parallel_side(std::string directory, m::MountInput config) {
    Consumer consumer;
    auto db = directory + "/settings.sqlite";
    database_statement(
        db,
        "CREATE TABLE pal_runtime_settings(setting_key TEXT PRIMARY KEY,setting_value TEXT NOT NULL,updated_at TEXT NOT NULL);"
        "INSERT INTO pal_runtime_settings VALUES('active_llm_endpoint_id','endpoint-a','initial');"
        "INSERT INTO pal_runtime_settings VALUES('think_level:endpoint-a','off','initial');",
        true);
    auto recovery = descriptors();
    recovery.replay_shapes.push_back("anthropic_messages");
    {
        auto key = p::runtime_key::resolve(directory, p::runtime_key::Policy::create_if_pristine);
        check(key.failure.ok() && key.key);
        b::DialogueOwner owner(directory, std::move(*key.key), recovery, 4);
        check(take<b::DialogueStarted>(consumer.finish(&owner, owner.start())).sequence == 0);
        auto generation = configure_controls(owner, config);
        check(bool(control<m::settings::Reply>(consumer, owner, m::settings::Configure{db})));
        auto selected = control<m::HostCatalogueSettingsReceipt>(
            consumer, owner, m::HostCatalogueSettingsQuery{generation, false, std::string(when)});
        check(selected.code == m::HostCatalogCode::ok && selected.setting.view &&
              selected.setting.view->active == "endpoint-a");
        successful(take<b::DialogueTurn>(consumer.finish(
                       &owner, owner.begin(bound_input(owner, generation, 'a', "baseline",
                                                       "baseline question")))),
                   1, "baseline answer");
        auto next = [&](b::DialogueStep step) {
            step = consume_boundaries(owner, std::move(step));
            auto* wait = std::get_if<b::DialogueWait>(&step);
            if (!wait)
                return step;
            pollfd item{wait->fd, POLLIN, 0};
            check(::poll(&item, 1, 10000) == 1);
            return owner.advance(wait->ticket);
        };
        auto side_success = [&](b::DialogueStep step, std::string expected) {
            auto result = take<b::DialogueTurn>(std::move(step));
            if (result.failure)
                std::cerr << "side failure " << static_cast<int>(result.failure->code) << '\n';
            check(result.transient && result.response && result.joined && !result.failure &&
                  !result.cleanup && !result.persistence && !result.memory_closed &&
                  !result.checkpoint && !result.outstanding_stream);
            check(std::get<ir::Text>(result.response->message.parts.front()).text == expected);
        };
        auto side_input =
            bound_input(owner, generation, 'a', "parallel-side", "parallel side question");
        side_input.transient = true;
        auto main_input =
            bound_input(owner, generation, 'a', "parallel-main", "parallel main question");
        b::DialogueStep main = consume_boundaries(owner, owner.begin(std::move(main_input)));
        auto main_ticket = std::get<b::DialogueWait>(main).ticket;
        check(take<pr::EpochObservation>(owner.side_epoch()).same(&side_input.epoch));
        b::DialogueStep side = owner.begin(std::move(side_input));
        auto side_ticket = std::get<b::DialogueWait>(side).ticket;
        check(main_ticket.session != side_ticket.session);
        check(take<b::DialogueStatus>(owner.status()).active_turns == 2);
        auto wrong = side_ticket;
        ++wrong.sequence;
        check(take<b::DialogueFault>(owner.advance(wrong)).code == b::DialogueCode::stale);
        check(
            !owner.close().closed &&
            take<b::DialogueFault>(owner.control(m::HostCatalogueRouteQuery{generation, {}, false}))
                    .code == b::DialogueCode::busy);
        // The private provider withholds both terminals until both actual
        // requests arrive. Watch both independent exact receipt channels.
        while (std::holds_alternative<b::DialogueWait>(main) ||
               std::holds_alternative<b::DialogueWait>(side)) {
            auto* a = std::get_if<b::DialogueWait>(&main);
            auto* z = std::get_if<b::DialogueWait>(&side);
            pollfd waits[]{{a ? a->fd : -1, POLLIN, 0}, {z ? z->fd : -1, POLLIN, 0}};
            check(::poll(waits, 2, 10000) > 0);
            if (a && waits[0].revents) {
                main = consume_boundaries(owner, owner.advance(a->ticket));
            }
            if (z && waits[1].revents)
                side = owner.advance(z->ticket);
        }
        successful(take<b::DialogueTurn>(std::move(main)), 2, "parallel main answer");
        side_success(std::move(side), "parallel side answer");
        check(take<b::DialogueStatus>(owner.status()).usage->total.request_count == 3);

        // Capture while the next ordinary record is active. Take the side
        // measurement only after that ordinary record is durably published.
        auto late_side = bound_input(owner, generation, 'a', "late-side", "late side question");
        late_side.transient = true;
        main = consume_boundaries(
            owner,
            owner.begin(bound_input(owner, generation, 'a', "late-main", "late main question")));
        check(take<pr::EpochObservation>(owner.side_epoch()).same(&late_side.epoch));
        side = owner.begin(std::move(late_side));
        check(std::holds_alternative<b::DialogueWait>(side));
        while (std::holds_alternative<b::DialogueWait>(main))
            main = consume_boundaries(owner, next(std::move(main)));
        successful(take<b::DialogueTurn>(std::move(main)), 3, "late main answer");
        check(take<b::DialogueStatus>(owner.status()).active_turns == 1);
        check(!owner.close().closed &&
              take<b::DialogueFault>(owner.offer_reset()).code == b::DialogueCode::busy);
        while (std::holds_alternative<b::DialogueWait>(side))
            side = next(std::move(side));
        side_success(std::move(side), "late side answer");
        auto status = take<b::DialogueStatus>(owner.status());
        check(status.active_turns == 0 && status.usage && status.usage->total.request_count == 5 &&
              status.usage->revision == 6);
        check(owner.close().closed);
    }
    auto restored = b::read_cold_restore(directory, std::move(recovery));
    check(restored.code == b::ColdRestoreCode::prepared && restored.sequence == 3 &&
          restored.memory && restored.memory->records->index().keys.size() == 3);
}

void human_session(std::string directory, m::MountInput config) {
    Consumer consumer;
    config.headers.push_back({"X-Fixture-Binding", "first"});
    auto db = directory + "/settings.sqlite";
    database_statement(
        db,
        "CREATE TABLE pal_runtime_settings(setting_key TEXT PRIMARY KEY, setting_value TEXT NOT NULL, updated_at TEXT NOT NULL);"
        "INSERT INTO pal_runtime_settings VALUES('active_llm_endpoint_id','endpoint-a','initial');"
        "INSERT INTO pal_runtime_settings VALUES('think_level:endpoint-a','off','initial');",
        true);
    auto key = p::runtime_key::resolve(directory, p::runtime_key::Policy::create_if_pristine);
    check(key.failure.ok() && key.key);
    b::DialogueOwner owner(directory, std::move(*key.key), descriptors(), 4);
    check(!take<b::DialogueStarted>(consumer.finish(&owner, owner.start())).restored);
    auto generation = configure_controls(owner, config);
    check(bool(control<m::settings::Reply>(consumer, owner, m::settings::Configure{db})));
    auto observed = control<m::HostCatalogueSettingsReceipt>(
        consumer, owner, m::HostCatalogueSettingsQuery{generation, false, std::string(when)});
    check(observed.code == m::HostCatalogCode::ok && observed.setting.view &&
          observed.setting.view->active == "endpoint-a");
    b::HumanDialogueSession session({64, 16, 3000, 3000});
    // A non-CLI adapter consumes the same typed native session. Attempted
    // recursive entry while waiting for the actual physical receipt is
    // refused before any mutation or route withdrawal.
    class Joiner final : public b::DialogueJoiner {
        Consumer* consumer_;
        b::HumanDialogueSession* session_;

      public:
        unsigned joined = 0;
        Joiner(Consumer* consumer, b::HumanDialogueSession* session)
            : consumer_(consumer), session_(session) {}
        int wait_identity(int fd) override {
            return wait_identity_fixture(fd);
        }
        std::optional<b::DialogueStep> finish(b::DialogueOwner* owner,
                                              b::DialogueStep step) override {
            ++joined;
            auto nested = session_->consume(owner, this, b::HumanLine{"/quit", 1});
            check(take<b::HumanFailed>(std::move(nested)).stage == b::HumanError::not_ready);
            check(!session_->close());
            return consumer_->finish(owner, std::move(step));
        }
    } joiner(&consumer, &session);
    auto call = [&](std::string line) {
        return session.consume(&owner, &joiner, {std::move(line), 1});
    };
    check(session.classify_control("/status").route == b::HumanControlRoute::unavailable);
    check(!session.activate(generation));
    check(take<b::HumanFailed>(call("/model")).stage == b::HumanError::not_ready && !joiner.joined);
    check(session.configure_identity("", "native fixed prompt") &&
          !session.configure_identity("", "replace"));
    check(!session.activate(generation));
    check(session.initialize_identity(true, &joiner) &&
          !session.initialize_identity(true, &joiner));
    check(session.activate(generation) && !session.activate(generation));
    using R = b::HumanControlRoute;
    check(session.classify_control(" /StAtUs@Pal ").route == R::status);
    check(session.classify_control("/InTeRrUpT@Pal").route == R::interrupt);
    check(session.classify_control("/QUIT@Pal").route == R::quit);
    auto side = session.classify_control("/BtW@Pal literal question");
    check(side.route == R::side_question && side.text == "literal question");
    check(session.classify_control("/btw").route == R::invalid_side_question);
    check(session.classify_control("/status extra").route == R::catalogue);
    check(session.classify_control("/llm_refresh@Pal").route == R::catalogue);
    check(session.classify_control("/unknown@Pal").route == R::catalogue);
    {
        using Code = pal::native_v1::execution::GateCode;
        auto plugin = [](std::uint64_t previous, std::uint64_t generation, std::string alias) {
            return b::PluginCommands{
                "example",
                previous,
                generation,
                {{{"/DeMo@Pal", "", "Plugin command", true},
                  {"", "DEMO", std::move(alias)},
                  1,
                  "Run demo",
                  "demo.open"},
                 {{"hidden", "", "Private", false}, {}, 2}},
                {{"demo_ping", 9, pal::native_v1::execution::GateMode::exclusive, true}},
                {"demo.details", "demo.open"}};
        };
        auto before = session.command_menu();
        auto first = session.publish_plugin_commands(plugin(0, 11, "/D@Pal"));
        check(first.code == Code::ok && first.mount);
        auto menu = session.command_menu();
        check(before && menu && menu->entries.size() == before->entries.size() + 1 &&
              menu->entries.back().name == "demo");
        auto plan = session.classify_control("/D@Pal one 'two words'");
        check(plan.route == R::plugin && plan.plugin && !plan.plugin->from_panel &&
              plan.plugin->name == "demo" && plan.plugin->binding_generation == 11 &&
              plan.plugin->slot == 1 &&
              plan.plugin->arguments == std::vector<std::string>{"one", "two words"} &&
              session.admits_plugin_command(*plan.plugin));
        check(session.classify_control("ordinary /d").route == R::ordinary &&
              session.classify_control("/hidden").route == R::plugin);
        auto action = take<b::PluginActionDeclaration>(
            session.resolve_plugin_action({*plan.plugin, "example", "demo_ping"}));
        check(action.slot == 9 && action.allow_during_maintenance &&
              action.access == pal::native_v1::execution::GateMode::exclusive);
        bool crossed = false;
        auto barrier = [&] {
            crossed = true;
            return false;
        };
        auto invalid = plugin(first.mount, 12, "invalid");
        invalid.declarations.front().info.description = std::string(257, 'x');
        check(session.publish_plugin_commands(invalid, barrier).code == Code::invalid && !crossed);
        invalid.declarations.front().info = {std::string(33, 'a'), "", "bad name", true};
        check(session.publish_plugin_commands(invalid, barrier).code == Code::invalid && !crossed);
        check(session.publish_plugin_commands(plugin(first.mount, 12, "valid"), barrier).code ==
                  Code::io_error &&
              crossed);
        check(session.admits_plugin_command(*plan.plugin));
        b::PluginCommands fill{"fill", 0, 1, {}, {}};
        for (std::size_t i = menu->entries.size(); i < 100; ++i)
            fill.declarations.push_back(
                {{"extra_" + std::to_string(i), "", "Extra", true}, {}, i + 1});
        auto full = session.publish_plugin_commands(std::move(fill));
        check(full.code == Code::ok && session.command_menu()->entries.size() == 100);
        auto replacement = plugin(first.mount, 12, "valid");
        replacement.declarations.front().info.description = "　";
        for (int i = 0; i < 256; ++i)
            replacement.declarations.front().info.description += "界";
        replacement.declarations.front().info.description += "　";
        replacement.declarations.back().info.description = std::string(300, 'x');
        replacement.declarations.push_back({{"blank", "", "　", true}, {}, 3});
        crossed = false;
        check(session.publish_plugin_commands(replacement, barrier).code == Code::io_error &&
              crossed);
        replacement.declarations.back().info.description = "Overflow";
        crossed = false;
        check(session.publish_plugin_commands(std::move(replacement), barrier).code == Code::full &&
              !crossed);
        check(session.admits_plugin_command(*plan.plugin));
        check(session.publish_plugin_commands({"fill", full.mount, 0, {}}).code == Code::ok);
        auto dangling = plugin(first.mount, 12, "dangling");
        dangling.interactions.clear();
        check(session.publish_plugin_commands(std::move(dangling)).code == Code::invalid);
        check(session.publish_plugin_commands({"peer", 0, 1, {}, {}, {"demo.open"}}).code ==
              Code::conflict);
        check(session.publish_plugin_commands({"peer", 0, 1, {}, {}, {"control.reset.confirm"}})
                  .code == Code::conflict);
        check(
            session.publish_plugin_commands({"peer", 0, 1, {}, {}, {"control.model.open"}}).code ==
            Code::conflict);
        check(session.publish_plugin_commands({"peer", 0, 1, {}, {}, {"control.action.dispatch"}})
                  .code == Code::invalid);
        auto peer = session.publish_plugin_commands({"peer", 0, 1, {}, {{"peer_ping", 9}}});
        check(peer.code == Code::ok);
        check(take<Code>(session.resolve_plugin_action({*plan.plugin, "peer", "peer_ping"})) ==
              Code::wrong_mount);
        check(take<Code>(session.resolve_plugin_action({*plan.plugin, "example", "peer_ping"})) ==
              Code::wrong_mount);
        auto conflict = plugin(first.mount, 12, "new_name");
        conflict.actions.front().kind = "peer_ping";
        check(session.publish_plugin_commands(std::move(conflict)).code == Code::conflict);
        check(session.classify_control("/new_name").route == R::catalogue);
        check(take<b::PluginActionDeclaration>(
                  session.resolve_plugin_action({*plan.plugin, "example", "demo_ping"}))
                  .slot == 9);
        check(session.publish_plugin_commands({"peer", peer.mount, 0, {}}).code == Code::ok);
        check(session.publish_plugin_commands(plugin(first.mount, 12, "status")).code ==
              Code::conflict);
        check(session.publish_plugin_commands(plugin(first.mount, 12, "hidden")).code ==
              Code::conflict);
        check(session.publish_plugin_commands({"other", first.mount, 0, {}}).code ==
              Code::wrong_mount);
        check(session.admits_plugin_command(*plan.plugin) &&
              session.classify_control("/d").route == R::plugin);
        auto terminal =
            take<b::HumanResidentReply>(session.begin_resident_control({"/control", 1, {}, {}}));
        auto all = take<b::HumanCommandCatalog>(std::move(terminal.reply));
        check(!terminal.menu && !all.commands.empty() && all.commands.back().name == "hidden" &&
              !all.commands.back().public_menu);
        auto panel = [&] {
            auto reply = take<b::HumanResidentReply>(
                session.begin_resident_control({"/control", 1, {}, {false, false, false, true}}));
            auto catalogue = take<b::HumanCommandCatalog>(std::move(reply.reply));
            check(!catalogue.commands.empty() && catalogue.commands.back().name == "demo" &&
                  std::ranges::all_of(catalogue.commands, [](auto const& entry) {
                      return entry.public_menu && entry.name != "hidden";
                  }));
            check(reply.menu && !reply.menu->buttons.empty() &&
                  reply.menu->buttons.back().label == "Run demo");
            return b::HumanMenuChoice{reply.menu->identity, reply.menu->buttons.back().token,
                                      b::HumanMenuKind::panel};
        };
        auto live = panel();
        auto selected = take<b::HumanControlPlan>(session.select_panel(live, 1));
        check(selected.plugin && selected.plugin->from_panel &&
              selected.plugin->mount == first.mount && selected.text == "/demo");
        check(selected.plugin->interaction_slot == 2 &&
              selected.plugin->interaction_key == "demo.open" &&
              selected.plugin->interaction_id == live.identity &&
              session.admits_plugin_command(*selected.plugin));
        auto wrong = *selected.plugin;
        wrong.interaction_slot = 1;
        check(!session.admits_plugin_command(wrong));
        wrong.interaction_key = "demo.details";
        check(!session.admits_plugin_command(wrong));
        check(take<b::HumanRefused>(session.select_panel(live, 1)).reason ==
              b::HumanRefusal::no_confirmation);
        auto stale = panel();
        auto second = session.publish_plugin_commands(plugin(first.mount, 12, "updated"));
        check(take<b::HumanRefused>(session.select_panel(stale, 1)).reason ==
              b::HumanRefusal::no_confirmation);
        check(second.code == Code::ok && second.mount != first.mount &&
              !session.admits_plugin_command(*plan.plugin));
        check(!session.admits_plugin_command(*selected.plugin));
        check(session.publish_plugin_commands({"example", first.mount, 0, {}}).code ==
              Code::withdrawn);
        check(take<Code>(session.resolve_plugin_action({*plan.plugin, "example", "demo_ping"})) ==
              Code::withdrawn);
        auto current = session.classify_control("/updated");
        check(session.classify_control("/d").route == R::catalogue && current.plugin &&
              session.admits_plugin_command(*current.plugin));
        std::thread outsider([&] {
            check(session.publish_plugin_commands({"example", second.mount, 0, {}}).code ==
                  Code::wrong_worker);
        });
        outsider.join();
        check(session.publish_plugin_commands({"example", second.mount, 0, {}}).code == Code::ok);
        check(!session.admits_plugin_command(*current.plugin) &&
              session.classify_control("/demo").route == R::catalogue);
        auto after = session.command_menu();
        check(after && after->entries.size() == before->entries.size() &&
              session.classify_control("/status").route == R::status);
    }
    check(session.classify_control("ordinary /status").route == R::ordinary);
    check(session.classify_control(std::string("/status\0", 8)).route == R::unavailable);
    std::thread foreign(
        [&] { check(session.classify_control("/status").route == R::unavailable); });
    foreign.join();
    auto proposal = take<b::HumanAdvice>(call("/MODEL@Pal endpoint-b low"));
    check(proposal.direct && !proposal.compact);
    // A new explicit reset draft displaces the model selection. An invalid
    // reset id cannot consume that draft, and a new model proposal displaces it.
    auto reset = take<b::HumanResetOffered>(call("/reset"));
    auto repeated = take<b::HumanResetOffered>(call("/reset"));
    check(reset.request_id == repeated.request_id && reset.sequence == repeated.sequence &&
          !reset.clear_personal);
    auto reset_all = take<b::HumanResetOffered>(call("/reset all"));
    check(reset_all.clear_personal && reset_all.request_id != reset.request_id);
    check(take<b::HumanRefused>(call("/reset confirm " + reset.request_id)).reason ==
          b::HumanRefusal::no_confirmation);
    check(take<b::HumanResetOffered>(call("/reset all")).request_id == reset_all.request_id);
    reset = take<b::HumanResetOffered>(call("/reset"));
    check(!reset.clear_personal && reset.request_id != reset_all.request_id);
    check(take<b::HumanRefused>(call("/reset confirm wrong")).reason ==
          b::HumanRefusal::no_confirmation);
    check(take<b::HumanResetOffered>(call("/reset")).request_id == reset.request_id);
    check(take<b::HumanRefused>(call("/confirm")).reason == b::HumanRefusal::no_confirmation);
    proposal = take<b::HumanAdvice>(call("/MODEL@Pal endpoint-b low"));
    check(proposal.direct && !proposal.compact);
    check(take<b::HumanRefused>(call("/reset confirm " + reset.request_id)).reason ==
          b::HumanRefusal::no_confirmation);
    check(setting(db, "active_llm_endpoint_id") == "endpoint-a");
    proposal = take<b::HumanAdvice>(call("/MODEL@Pal endpoint-b low"));
    check(proposal.direct && !proposal.compact);
    auto different = session.consume(&owner, &joiner, {"/confirm", 2});
    check(take<b::HumanRefused>(std::move(different)).reason == b::HumanRefusal::no_confirmation);
    check(take<b::HumanRefused>(call("/confirm")).reason == b::HumanRefusal::no_confirmation);
    check(setting(db, "active_llm_endpoint_id") == "endpoint-a");
    proposal = take<b::HumanAdvice>(call("/MODEL@Pal endpoint-b low"));
    check(proposal.direct && !proposal.compact);
    auto selected = take<m::HostSelectionReceipt>(call("/confirm"));
    check(selected.settings_committed && selected.published && selected.setting.view &&
          selected.setting.view->active == "endpoint-b" && selected.setting.view->effort == "low");
    check(take<b::HumanRefused>(call("/confirm")).reason == b::HumanRefusal::no_confirmation);
    auto stale = take<b::HumanAdvice>(call("/model endpoint-c low"));
    check(stale.direct);
    successful(take<b::DialogueTurn>(call("first question")), 1, "/think high");
    check(take<b::HumanRefused>(call("/confirm")).reason == b::HumanRefusal::no_confirmation);
    // An assistant's command-looking string is a response only. It never
    // passed through the human session or changed the durable effort.
    auto read = take<m::HostCatalogueEffortReadReceipt>(call("/think"));
    check(read.code == m::HostCatalogCode::ok && read.entries.size() == 1 &&
          read.entries.front().effective == "low");
    auto rejected = take<b::HumanRefused>(call("/think nonexistent"));
    check(rejected.reason == b::HumanRefusal::effort && rejected.evidence.receipt);
    auto before = joiner.joined;
    check(take<b::HumanFailed>(call(std::string(1, static_cast<char>(0xff)))).stage ==
              b::HumanError::invalid_input &&
          joiner.joined == before);
    check(take<b::HumanRefused>(call("/unknown")).reason == b::HumanRefusal::unknown_command &&
          joiner.joined == before);
    check(std::holds_alternative<b::HumanQuit>(call("/quit")) && joiner.joined == before);
    check(session.close() && session.close() &&
          take<b::HumanFailed>(call("/think")).stage == b::HumanError::not_ready);
    check(session.classify_control("/status").route == R::unavailable);
    check(setting(db, "active_llm_endpoint_id") == "endpoint-b" &&
          setting(db, "think_level:endpoint-b") == "low");
    check(owner.close().closed);
}
#ifdef PAL_NATIVE_TEST_TEXT_EFFECTS
#ifdef PAL_NATIVE_TEST_TEXT_PORTAL
void check_text_portal(b::DialogueTextEffects& effects, uv_loop_t& loop,
                       m::replay::CatalogBinding binding, std::string payload) {
    Py_Initialize();
    auto* globals = PyModule_GetDict(PyImport_AddModule("__main__"));
    auto* value = PyUnicode_FromStringAndSize(payload.data(), payload.size());
    check(value && PyDict_SetItemString(globals, "payload", value) == 0);
    Py_DECREF(value);
    check(PyRun_SimpleString(R"PY(
import asyncio, queue, threading, sys
from pal.plugins.native_text_mailbox import NativeTextMailbox
from pal.plugins.native_text import TextInvocationError
from pal.shared.isolated_text import IsolatedTextRequest, TextPolicy
ready = queue.Queue()
finished = []
async def client():
    mailbox = NativeTextMailbox("endpoint-c", (("endpoint-c", payload),))
    ready.put((mailbox.token, mailbox.descriptor))
    model = mailbox.model
    def request(user="Only this", purpose="review"):
        return IsolatedTextRequest(model.capture(), "memory:dreaming:fixture", purpose, "Private instructions", user, TextPolicy(32, "off", 3))
    try:
        await model.generate(request(purpose="wrong"))
    except TextInvocationError as error:
        assert error.submission == "not_submitted" and error.kind == "revoked"
    else:
        raise AssertionError("unauthorized purpose")
    from dataclasses import replace
    try:
        await model.measure(replace(request(), policy=TextPolicy(32, "unknown_level", 3)))
    except TextInvocationError as error:
        assert error.submission == "not_submitted" and error.kind == "schema"
    else:
        raise AssertionError("invalid thinking level")
    assert (await model.measure(request())).ready
    assert not (await model.measure(request("x"*64000))).ready
    partial = await model.generate(request())
    assert partial.finish_reason == "length" and partial.text == "partial plugin result"
    try:
        await model.generate(request())
    except TextInvocationError as error:
        assert error.submission == "submitted" and error.kind == "provider" and "HTTP 429" in error.diagnostic, error
    else:
        raise AssertionError("lost provider failure")
    completed = await model.generate(request())
    assert completed.text == "private plugin result" and completed.finish_reason == "stop"
    assert (completed.input_tokens, completed.output_tokens) == (20, 4)
    mailbox.close()
    assert not {"pal.llm", "pal.core", "_pal_native_resident"}.intersection(sys.modules)
    finished.append(True)
async def refused_settlement():
    import pal.plugins.native_text_mailbox as transport
    def refuse(*args):
        assert threading.current_thread() is not threading.main_thread()
        return 0
    transport.settle_text_request = refuse
    mailbox = NativeTextMailbox("endpoint-c", (("endpoint-c", payload),))
    ready.put((mailbox.token, mailbox.descriptor))
    request = IsolatedTextRequest(mailbox.model.capture(), "memory:dreaming:fixture", "review", "Private instructions", "Only this", TextPolicy(32, "off", 3))
    try:
        await mailbox.model.measure(request)
    except TextInvocationError as error:
        assert error.submission == "unknown" and error.kind == "transport"
    else:
        raise AssertionError("unconfirmed settlement reported success")
    mailbox.close()
    finished.append(False)
async def exercise():
    await client()
    await refused_settlement()
worker = threading.Thread(target=asyncio.run, args=(exercise(),))
worker.start()
token, descriptor = ready.get(timeout=5)
)PY") == 0);
    auto factory = b::make_python_language_ports({});
    check(factory && !factory->create_text("invalid"));
    for (bool refused : {false, true}) {
        if (refused)
            check(PyRun_SimpleString("token, descriptor = ready.get(timeout=5)") == 0);
        auto* token = PyUnicode_AsUTF8(PyDict_GetItemString(globals, "token"));
        int fd = int(PyLong_AsLong(PyDict_GetItemString(globals, "descriptor")));
        check(token && fd >= 0);
        auto port = factory->create_text(token);
        check(bool(port));
        auto* state = PyEval_SaveThread();
        std::optional<b::TextExchangeJoin> joined;
        check(b::attach_text_exchange(&loop, fd, std::move(port), lease::access::make_rw(effects),
                                      {{"memory:dreaming:fixture", "review", binding}},
                                      [&](b::TextExchangeJoin result) {
                                          check(!joined);
                                          joined.emplace(std::move(result));
                                      }) == 0);
        check(uv_run(&loop, UV_RUN_DEFAULT) == 0 && joined);
        check(!joined->system && !joined->cleanup && !joined->disconnect);
        if (refused)
            check(joined->code == b::TextExchangeCode::settle && !joined->settled &&
                  !joined->outstanding.empty());
        else
            check(joined->code == b::TextExchangeCode::joined && joined->settled == 7 &&
                  joined->outstanding.empty());
        PyEval_RestoreThread(state);
    }
    check(PyRun_SimpleString("worker.join(5); assert finished == [True,False]") == 0);
    check(factory->retire(true));
    factory.reset();
    check(Py_FinalizeEx() == 0);
}
#endif
void check_private_effects(std::unique_ptr<b::DialogueOwner> owner, std::uint64_t generation) {
    namespace n = pal::native_v1;
    struct PrivateSink final : b::DialogueTextSink {
        n::Reply::Result enqueue(b::DialogueTextDelivery) noexcept override {
            check(false);
            return n::DeliveryRejected{"unexpected private delivery"};
        }
        void preview(b::DialogueTextDelivery) noexcept override {
            check(false);
        }
        void diagnose(b::DialogueTextDiagnostic) noexcept override {
            check(false);
        }
        void settled(b::DialogueTextSettlement) noexcept override {
            check(false);
        }
    };
    uv_loop_t loop{};
    check(uv_loop_init(&loop) == 0);
    b::DialogueTextEffects port;
    check(port.attach(&loop, std::move(owner), generation, {}, std::make_unique<PrivateSink>()));
    unsigned calls = 0;
    check(port.capture_text_endpoint({}, {}) == n::Enqueue::invalid);
    std::optional<b::IsolatedText> captured;
    std::string metadata;
    auto accepted = port.capture_text_endpoint({}, [&](b::TextCaptureResult value) {
        auto receipt = take<m::HostTextEndpointReceipt>(std::move(value));
        check(receipt.code == m::HostCatalogCode::ok && receipt.endpoint &&
              receipt.endpoint->binding.endpoint == "endpoint-c");
        ++calls;
        metadata = receipt.endpoint->public_metadata;
        b::IsolatedText request{"review",
                                "memory:dreaming:fixture",
                                "Private instructions",
                                "Only this",
                                std::move(receipt.endpoint->binding),
                                32,
                                ir::Thinking::off,
                                3000};
        captured = request;
        auto measured = port.isolated_text(
            request, b::TextOperation::measure, [&, request](b::TextRunResult result) {
                auto report = take<b::TextMeasurement>(std::move(result));
                check(report.ready && report.estimated_input_tokens > 0);
                ++calls;
                auto submitted = port.isolated_text(
                    request, b::TextOperation::generate, [&](b::TextRunResult answer) {
                        auto completion = take<b::TextCompletion>(std::move(answer));
                        check(completion.finish == ir::Finish::stop &&
                              completion.text == "private plugin result");
                        check(completion.input_tokens == 20 && completion.output_tokens == 4 &&
                              completion.cost == 0);
                        ++calls;
                    });
                check(submitted == n::Enqueue::queued);
                check(!port.stop_side({}, {}));
            });
        check(measured == n::Enqueue::queued);
        check(port.capture_text_endpoint({}, [](b::TextCaptureResult) { check(false); }) ==
              n::Enqueue::full);
    });
    check(accepted == n::Enqueue::queued && calls == 0);
    check(!port.detach().closed);
    check(uv_run(&loop, UV_RUN_DEFAULT) == 0 && calls == 3 && captured);
    auto invoke = [&](b::IsolatedText input, b::TextOperation operation) {
        std::optional<b::TextRunResult> result;
        check(port.isolated_text(std::move(input), operation, [&](b::TextRunResult value) {
            check(!result);
            result.emplace(std::move(value));
        }) == n::Enqueue::queued);
        check(uv_run(&loop, UV_RUN_DEFAULT) == 0 && result);
        return std::move(*result);
    };
    auto stale = *captured;
    ++stale.binding.generation;
    auto refused = take<b::TextFailure>(invoke(std::move(stale), b::TextOperation::measure));
    check(refused.primary && refused.submission == m::Extent::not_submitted);
    auto huge = *captured;
    huge.user.assign(64000, 'x');
    auto full = take<b::TextMeasurement>(invoke(std::move(huge), b::TextOperation::measure));
    check(!full.ready && full.estimated_input_tokens > 4096);
#ifdef PAL_NATIVE_TEST_TEXT_PORTAL
    check_text_portal(port, loop, captured->binding, std::move(metadata));
#else
    auto partial = take<b::TextCompletion>(invoke(*captured, b::TextOperation::generate));
    check(partial.finish == ir::Finish::length && partial.text == "partial plugin result" &&
          partial.output_tokens == 4);
    auto failure = take<b::TextFailure>(invoke(*captured, b::TextOperation::generate));
    check(failure.submission == m::Extent::submitted && failure.primary &&
          failure.primary->http_status == 429 && failure.primary->model_kind);
#endif
    bool joined = false;
    check(port.capture_text_endpoint({"missing"}, [&](b::TextCaptureResult value) {
        check(!joined && take<m::HostTextEndpointReceipt>(std::move(value)).code ==
                             m::HostCatalogCode::invalid);
        ++calls;
    }) == n::Enqueue::queued);
    port.quiesce([&] {
        check(calls == 4);
        joined = true;
    });
    check(!joined && uv_run(&loop, UV_RUN_DEFAULT) == 0 && joined);
    check(port.detach().closed);
    check(uv_run(&loop, UV_RUN_DEFAULT) == 0 && uv_loop_close(&loop) == 0);
}
#endif
void controls(std::string directory, m::MountInput config, bool isolated) {
    Consumer consumer;
    config.headers.push_back({"X-Fixture-Binding", "first"});
    auto db = directory + "/settings.sqlite";
    database_statement(
        db,
        "CREATE TABLE pal_runtime_settings(setting_key TEXT PRIMARY KEY, setting_value TEXT NOT NULL, updated_at TEXT NOT NULL);"
        "INSERT INTO pal_runtime_settings VALUES('active_llm_endpoint_id','endpoint-a','initial');"
        "INSERT INTO pal_runtime_settings VALUES('think_level:endpoint-a','off','initial');",
        true);
    {
        auto key = p::runtime_key::resolve(directory, p::runtime_key::Policy::create_if_pristine);
        check(key.failure.ok() && key.key);
        b::DialogueOwner owner(directory, std::move(*key.key), descriptors(), 4);
        check(!take<b::DialogueStarted>(consumer.finish(&owner, owner.start())).restored);
        auto generation = configure_controls(owner, config);
        auto missing = control<m::settings::Reply>(
            consumer, owner, m::settings::Configure{directory + "/absent.sqlite"});
        check(!missing && !std::filesystem::exists(directory + "/absent.sqlite"));
        check(bool(control<m::settings::Reply>(consumer, owner, m::settings::Configure{db})));
        auto unobserved =
            owner.begin(bound_input(owner, generation, 'a', "unobserved", "not a request"));
        check(take<b::DialogueFault>(std::move(unobserved)).code ==
              b::DialogueCode::settings_unobserved);
        auto captured = control<m::HostCatalogueSettingsReceipt>(
            consumer, owner, m::HostCatalogueSettingsQuery{generation, false, std::string(when)});
        check(captured.code == m::HostCatalogCode::ok && captured.setting.storage &&
              captured.setting.view && captured.setting.view->active == "endpoint-a" &&
              captured.setting.view->observed == "endpoint-a");
        auto capture = [&](std::optional<std::string> preferred) {
            auto result = take<b::DialogueControlReceipt>(
                consumer.finish(&owner, owner.capture_text_endpoint({std::move(preferred)})));
            check(!result.confirmable && !result.compact_confirmable);
            return take<m::HostTextEndpointReceipt>(std::move(result.value));
        };
        auto cold = advice(consumer, owner, generation, 'b', "low", true);
        check(setting(db, "active_llm_endpoint_id") == "endpoint-a");
        if (isolated) {
            auto missing = capture("missing");
            check(missing.code == m::HostCatalogCode::invalid && !missing.endpoint);
            auto unavailable = capture({});
            check(unavailable.code == m::HostCatalogCode::invalid && !unavailable.endpoint);
            check(take<b::DialogueFault>(owner.capture_text_endpoint({""})).code ==
                  b::DialogueCode::invalid);
            check(capture("endpoint-c").code == m::HostCatalogCode::ok);
        }
        auto wrong = cold.ticket;
        ++wrong.sequence;
        check(take<b::DialogueFault>(
                  owner.control(b::DialogueConfirmSelection{wrong, std::string(when)}))
                  .code == b::DialogueCode::advice_required);
        selected(consumer, owner, cold.ticket, "endpoint-b", "low");
        check(setting(db, "active_llm_endpoint_id") == "endpoint-b" &&
              setting(db, "think_level:endpoint-b") == "low");
        auto effort = control<m::HostCatalogueEffortReceipt>(
            consumer, owner,
            m::HostCatalogueEffortCommit{generation, {}, "high", std::string(when)});
        check(effort.code == m::HostCatalogCode::ok && effort.endpoint == "endpoint-b" &&
              effort.setting.storage &&
              effort.setting.storage.extent == m::settings::Extent::committed &&
              setting(db, "think_level:endpoint-b") == "high");
        successful(take<b::DialogueTurn>(consumer.finish(
                       &owner, owner.begin(bound_input(owner, generation, 'b', "first",
                                                       "first question")))),
                   1, "private first answer");
        if (isolated) {
            using Op = b::TextOperation;
            auto active = capture({});
            check(active.code == m::HostCatalogCode::ok && active.endpoint &&
                  active.endpoint->binding.endpoint == "endpoint-b");
            std::cout << "text-endpoint " << active.endpoint->public_metadata << '\n';
            auto facts = ir::Json::parse(active.endpoint->public_metadata, nullptr, false);
            check(facts.is_object() && facts["endpoint_id"] == "endpoint-b" &&
                  facts["max_output_tokens"] == "64" &&
                  facts["thinking_levels"] == ir::Json::array({"off", "low", "high"}) &&
                  facts["capabilities_wire"] == R"({"wide":1267650600228229401496703205376})" &&
                  !facts.contains("base_url") && !facts.contains("headers") &&
                  !facts.contains("credential_ref"));
            b::IsolatedText request{"proposal",
                                    "memory:dreaming:fixture",
                                    "Merge instructions",
                                    R"({"clusters":[]})",
                                    active.endpoint->binding,
                                    48,
                                    ir::Thinking::low,
                                    3000};
            auto invalid = request;
            invalid.scope = "pal:resident";
            check(take<b::DialogueFault>(owner.isolated_text(invalid, Op::generate)).code ==
                  b::DialogueCode::invalid);
            auto invoke = [&](b::IsolatedText input, Op operation) {
                auto step = owner.isolated_text(std::move(input), operation);
                check(take<b::DialogueFault>(owner.isolated_text(request, Op::measure)).code ==
                      b::DialogueCode::busy);
                auto report = take<b::DialogueTurn>(consumer.finish(&owner, std::move(step)));
                check(report.transient && !report.history_opened && !report.history_accepted &&
                      !report.memory_closed && !report.checkpoint && !report.cleanup &&
                      !report.persistence && !report.cancelled);
                return report;
            };
            auto stale = request;
            ++stale.binding.owner;
            auto foreign = invoke(stale, Op::measure);
            check(foreign.failure && foreign.extent == m::Extent::not_submitted &&
                  !foreign.measured_input);
            stale = request;
            ++stale.binding.generation;
            auto rejected = invoke(stale, Op::generate);
            check(rejected.failure && rejected.extent == m::Extent::not_submitted &&
                  !rejected.response && !rejected.measured_input);
            for (bool review : {false, true}) {
                if (review) {
                    request.id = "review";
                    request.system = "Review instructions";
                    request.user = R"({"candidate":"merged"})";
                    auto target = capture("endpoint-c");
                    check(target.code == m::HostCatalogCode::ok && target.endpoint &&
                          target.endpoint->binding.endpoint == "endpoint-c");
                    request.binding = std::move(target.endpoint->binding);
                    request.output = 32;
                    request.effort = ir::Thinking::off;
                }
                auto measured = invoke(request, Op::measure);
                check(!measured.failure && measured.measured_input &&
                      *measured.measured_input > 0 && measured.extent == m::Extent::not_submitted &&
                      !measured.joined && !measured.response);
                if (review) {
                    auto partial = invoke(request, Op::generate);
                    check(!partial.failure && partial.joined && partial.response &&
                          partial.response->finish_reason == ir::Finish::length);
                }
                auto generated = invoke(request, Op::generate);
                check(!generated.failure && generated.joined && generated.response &&
                      !generated.measured_input);
                check(std::get<ir::Text>(generated.response->message.parts.front()).text ==
                      (review ? "review answer" : "merge answer"));
                check(setting(db, "active_llm_endpoint_id") == "endpoint-b" &&
                      setting(db, "think_level:endpoint-b") == "high");
            }
        }
        auto incompatible = advice(consumer, owner, generation, 'a', "off", false);
        check(take<b::DialogueFault>(owner.control(b::DialogueConfirmSelection{incompatible.ticket,
                                                                               std::string(when)}))
                  .code == b::DialogueCode::advice_required);
        check(setting(db, "active_llm_endpoint_id") == "endpoint-b");
        auto stale = advice(consumer, owner, generation, 'c', "low", true);
        auto read = control<m::HostCatalogueEffortReadReceipt>(
            consumer, owner, m::HostCatalogueEffortRead{generation, {}, false, ""});
        check(read.code == m::HostCatalogCode::ok && read.storage && read.entries.size() == 1 &&
              read.entries.front().effective == "high");
        check(take<b::DialogueFault>(
                  owner.control(b::DialogueConfirmSelection{stale.ticket, std::string(when)}))
                  .code == b::DialogueCode::advice_required);
        auto compatible = advice(consumer, owner, generation, 'c', "low", true);
        selected(consumer, owner, compatible.ticket, "endpoint-c", "low");
        auto wrong_route = take<b::DialogueTurn>(consumer.finish(
            &owner,
            owner.begin(bound_input(owner, generation, 'b', "wrong-route", "wrong route"))));
        rejected(std::move(wrong_route), 2, false, m::Extent::not_submitted);
        auto candidate = control_catalog(config, generation);
        auto wrong_mount = *candidate.endpoints.back().mount->spec();
        wrong_mount.options = R"({"replay_bindings":[]})";
        candidate.endpoints.back().mount.emplace(std::move(wrong_mount));
        auto wrong_options = take<m::HostCatalogReceipt>(owner.configure(std::move(candidate)));
        check(wrong_options.code == m::HostCatalogCode::invalid &&
              wrong_options.generation == generation && wrong_options.refused == "endpoint-c");
        auto wrong_access = control_catalog(config, generation);
        wrong_access.endpoints.back().access->input.url = "https://invalid.example";
        auto access_refused = take<m::HostCatalogReceipt>(owner.configure(std::move(wrong_access)));
        check(access_refused.code == m::HostCatalogCode::invalid &&
              access_refused.generation == generation && access_refused.refused == "endpoint-c");
        config.headers.back().value = "second";
        auto refreshed_catalogue =
            take<m::HostCatalogReceipt>(owner.configure(control_catalog(config, generation)));
        check(refreshed_catalogue.code == m::HostCatalogCode::ok &&
              refreshed_catalogue.generation == generation + 1 && refreshed_catalogue.before == 3 &&
              refreshed_catalogue.count == 3);
        generation = refreshed_catalogue.generation;
        auto observed = control<m::HostCatalogueSettingsReceipt>(
            consumer, owner, m::HostCatalogueSettingsQuery{generation, false, std::string(when)});
        check(observed.code == m::HostCatalogCode::ok && observed.setting.view &&
              observed.setting.view->active == "endpoint-c");
        successful(take<b::DialogueTurn>(consumer.finish(
                       &owner, owner.begin(bound_input(owner, generation, 'c', "second",
                                                       "second question")))),
                   3, "private second answer");
        // An independent settings writer wins after advice. Actual selection
        // CAS must refuse the stale observation without an orphan effort write.
        auto conflict = advice(consumer, owner, generation, 'b', "off", true);
        database_statement(
            db,
            "UPDATE pal_runtime_settings SET setting_value='endpoint-a' WHERE setting_key='active_llm_endpoint_id'");
        auto refused = control<m::HostSelectionReceipt>(
            consumer, owner, b::DialogueConfirmSelection{conflict.ticket, std::string(when)});
        check(refused.code == m::HostSelectionCode::conflict && !refused.settings_committed &&
              setting(db, "active_llm_endpoint_id") == "endpoint-a" &&
              setting(db, "think_level:endpoint-b") == "high");
        check(take<b::DialogueFault>(owner.begin(bound_input(owner, generation, 'c',
                                                             "refresh-required", "not a request")))
                  .code == b::DialogueCode::settings_unobserved);
        auto refreshed = control<m::HostCatalogueSettingsReceipt>(
            consumer, owner, m::HostCatalogueSettingsQuery{generation, false, std::string(when)});
        check(refreshed.code == m::HostCatalogCode::ok && refreshed.setting.view &&
              refreshed.setting.view->active == "endpoint-c" &&
              refreshed.setting.view->observed == "endpoint-a");
        auto repair = advice(consumer, owner, generation, 'c', "low", true);
        selected(consumer, owner, repair.ticket, "endpoint-c", "low");
        check(owner.close().closed);
    }
    {
        auto key = p::runtime_key::resolve(directory, p::runtime_key::Policy::require_existing);
        check(key.failure.ok() && key.key);
        auto restored =
            std::make_unique<b::DialogueOwner>(directory, std::move(*key.key), descriptors(), 4);
        auto& owner = *restored;
        auto startup = take<b::DialogueStarted>(consumer.finish(&owner, owner.start()));
        check(startup.restored && startup.sequence == 3);
        auto generation = configure_controls(owner, config);
        check(bool(control<m::settings::Reply>(consumer, owner, m::settings::Configure{db})));
        auto captured = control<m::HostCatalogueSettingsReceipt>(
            consumer, owner, m::HostCatalogueSettingsQuery{generation, false, std::string(when)});
        check(captured.code == m::HostCatalogCode::ok && captured.setting.view &&
              captured.setting.view->active == "endpoint-c" &&
              captured.setting.view->effort == "low");
        successful(take<b::DialogueTurn>(consumer.finish(
                       &owner, owner.begin(bound_input(owner, generation, 'c', "third",
                                                       "third question")))),
                   4, "private third answer");
#ifdef PAL_NATIVE_TEST_TEXT_EFFECTS
        if (isolated)
            check_private_effects(std::move(restored), generation);
        else
#endif
            check(owner.close().closed);
    }
    check(setting(db, "active_llm_endpoint_id") == "endpoint-c" &&
          setting(db, "think_level:endpoint-c") == "low");
    auto final = b::read_cold_restore(directory, descriptors());
    check(final.code == b::ColdRestoreCode::prepared && final.sequence == 4 && final.memory &&
          final.memory->records->index().keys.size() == 4);
}
// Actual model lane consumer for one explicit human-requested compact
// candidate. All model-side IO and retained request authority are the
// production native host; this fixture only joins its exact receipts.
b::SemanticCompactCandidate compact_model_candidate(std::string directory, std::string db,
                                                    m::HostEndpointPolicyQuery query,
                                                    pr::CompactProjection const& source,
                                                    std::string run) {
    m::ModelHostPort host(4);
    check(std::holds_alternative<m::Joined>(
        host.configure_secrets({directory, "fixture", "fixture-host"})));
    check(bool(host.apply_settings(m::settings::Configure{db})));
    auto catalogue =
        take<m::HostCatalogReceipt>(host.configure_persisted_catalogue({0, std::move(query)}));
    check(catalogue.code == m::HostCatalogCode::ok && catalogue.generation == 1);
    auto settings = host.capture_catalogue_settings({1, false, std::string(when)});
    check(settings.code == m::HostCatalogCode::ok && settings.setting.view &&
          settings.setting.view->active == "mirror-offline");
    auto binding = host.read_catalogue_binding({1, {}, false});
    check(binding.code == m::HostCatalogCode::ok && binding.binding && binding.compact_route &&
          binding.compact_route->mode == m::HostCompactMode::semantic_checkpoint &&
          binding.compact_route->visible_tokens == 2048);
    m::HostGenerationPolicyQuery policy{binding.binding->endpoint,
                                        binding.binding->digest,
                                        1,
                                        {64,
                                         {},
                                         {},
                                         {},
                                         ir::ThinkingSelection::configured,
                                         {m::policy::Configured::unresolved, {}}},
                                        {},
                                        false,
                                        std::string(when)};
    m::budget::Limits limits{0, 0, 0, 16, 0, 0, false, false, true, true};
    auto wrong_mode = binding;
    wrong_mode.compact_route->mode = m::HostCompactMode::opaque_window;
    check(std::holds_alternative<h::TableOutcome>(
        b::SemanticCompactProjection::prepare(&source, wrong_mode, policy, limits, run)));
    m::budget::PaidHotCompact hot{{{binding.binding->generation, "pal:resident", "binding", "epoch",
                                    binding.binding->endpoint},
                                   1,
                                   1,
                                   "turn"},
                                  1e12};
    auto hot_projection = take<b::SemanticCompactProjection>(b::SemanticCompactProjection::prepare(
        &source, wrong_mode, policy, limits, run, {}, false, hot));
    auto hot_request = hot_projection.preparation();
    check(hot_request.hot_compact == hot && hot_request.semantic_checkpoint &&
          hot_request.budget.request.key.scope == "pal:resident" &&
          hot_request.budget.request.surface->logical_scope_id == "pal:resident");
    auto projection = take<b::SemanticCompactProjection>(
        b::SemanticCompactProjection::prepare(&source, binding, policy, limits, run));
    auto call = [&](m::ModelAsyncInput input) -> m::ModelAsyncResult {
        auto opened = host.begin_native_async(std::move(input));
        check(bool(opened.status) && opened.fd >= 0);
        pollfd poller{opened.fd, POLLIN, 0};
        for (;;) {
            check(::poll(&poller, 1, 3000) == 1 && (poller.revents & POLLIN));
            auto got = host.take_native_async(opened.ticket);
            check(bool(got.status));
            if (!got.value)
                continue;
            check(host.take_native_async(opened.ticket).status.code == m::PollCode::stale);
            return std::move(*got.value);
        }
    };
    auto missing_paid = take<m::HostCataloguePrepared>(call(std::move(hot_request)));
    check(missing_paid.hot_compact == m::budget::PaidHotCompactCheck::stale &&
          !missing_paid.prepared);
    auto bad = projection.preparation();
    bad.budget.request.surface->policy.tool_choice = "auto";
    auto refused = take<m::HostCataloguePrepared>(call(std::move(bad)));
    check(refused.admission.code == m::HostCatalogCode::invalid && !refused.prepared);
    auto frozen_tools = take<ir::ToolBatch>(
        ir::NativeValues::seal_tools({{"lookup_note", "Read a note", {{"type", "object"}}}}));
    check(std::holds_alternative<h::TableOutcome>(b::SemanticCompactProjection::prepare(
        &source, binding, policy, limits, run, {}, false, {}, frozen_tools, "required")));
    auto with_tools = take<b::SemanticCompactProjection>(b::SemanticCompactProjection::prepare(
        &source, binding, policy, limits, run, {}, false, {}, frozen_tools, "auto"));
    auto bad_tools = with_tools.preparation();
    bad_tools.budget.request.surface->policy.tool_choice = "required";
    auto refused_tools = take<m::HostCataloguePrepared>(call(std::move(bad_tools)));
    check(refused_tools.admission.code == m::HostCatalogCode::invalid && !refused_tools.prepared);
    auto prepared_tools = take<m::HostCataloguePrepared>(call(with_tools.preparation()));
    check(prepared_tools.admission.code == m::HostCatalogCode::ok && prepared_tools.prepared &&
          prepared_tools.prepared->input);
    // Reject an incomplete count receipt before accessing its tool surface.
    auto missing_right = take<m::HostCataloguePrepared>(call(with_tools.preparation()));
    check(missing_right.prepared && missing_right.prepared->input);
    missing_right.prepared->input->right = {};
    auto refusal = take<m::Failure>(with_tools.bind(std::move(missing_right), 3000));
    check(refusal.kind == m::FailureKind::invalid_request &&
          refusal.extent == m::Extent::not_submitted);
    auto opening_tools =
        take<m::BoundGenerateOpening>(with_tools.bind(std::move(prepared_tools), 3000));
    check(opening_tools.seed.right && opening_tools.seed.right->tools == frozen_tools &&
          opening_tools.seed.right->policy.tool_choice == "auto");
    ir::Response tool_reply;
    tool_reply.finish_reason = ir::Finish::stop;
    tool_reply.message.role = ir::Role::assistant;
    tool_reply.message.state = ir::State::complete;
    tool_reply.message.message_id = "compact-tool-reply";
    tool_reply.message.parts.emplace_back(
        ir::ToolCall{"call_1", "lookup_note", ir::Json::object()});
    auto sealed_tool_reply =
        take<ir::ResponseRef>(ir::NativeValues::seal_response(std::move(tool_reply)));
    check(std::holds_alternative<m::Failure>(with_tools.candidate(std::move(sealed_tool_reply))));
    auto prepared = take<m::HostCataloguePrepared>(call(projection.preparation()));
    if (prepared.admission.code != m::HostCatalogCode::ok || !prepared.prepared ||
        !prepared.prepared->input) {
        std::cerr << "semantic compact prepare " << static_cast<int>(prepared.admission.code)
                  << " policy " << static_cast<int>(prepared.admission.result.decision.code)
                  << '\n';
        if (prepared.prepared)
            std::cerr << prepared.prepared->budget.count.plan.measured.diagnostic << '\n';
    }
    auto bound = projection.bind(std::move(prepared), 3000);
    if (auto* failure = std::get_if<m::Failure>(&bound))
        std::cerr << "semantic compact bind: " << failure->diagnostic << '\n';
    if (auto* plan = std::get_if<m::HostCataloguePrepared>(&bound)) {
        if (plan->prepared)
            std::cerr << "semantic compact count action: "
                      << static_cast<int>(plan->prepared->budget.count.plan.policy.count) << '\n';
    }
    auto opening = take<m::BoundGenerateOpening>(std::move(bound));
    auto wrong_prefix = opening;
    wrong_prefix.projection.detached = {};
    auto blocked = take<m::Failure>(take<m::HostGenerateResult>(
        call(m::BoundRetainedGenerate{std::move(wrong_prefix), "bad-compact", false})));
    check(blocked.extent == m::Extent::not_submitted);
    auto generated = take<m::HostGenerateResult>(
        call(m::BoundRetainedGenerate{std::move(opening), "compact-response", false}));
    if (auto* failure = std::get_if<m::Failure>(&generated))
        std::cerr << "semantic compact generate: " << failure->diagnostic << '\n';
    auto stream = take<m::HostOpened>(std::move(generated));
    ir::ResponseRef response;
    for (unsigned i = 0; i < 1000; ++i) {
        auto observed = take<m::Observed>(call(m::AsyncObserve{stream.id}));
        auto observation = take<m::HostObservation>(std::move(observed));
        if (auto* completed = std::get_if<m::Completed>(&observation.value)) {
            response = std::move(completed->response);
            break;
        }
        if (auto* failure = std::get_if<m::Failure>(&observation.value))
            std::cerr << "semantic compact response: " << failure->diagnostic << '\n';
        check(std::holds_alternative<m::Activity>(observation.value));
    }
    check(bool(response));
    check(std::holds_alternative<m::Joined>(take<m::CloseResult>(call(m::AsyncClose{stream.id}))));
    auto validated = projection.candidate(std::move(response));
    if (auto* failure = std::get_if<b::CompactCandidateFailure>(&validated))
        std::cerr << "semantic compact candidate: " << failure->diagnostic << '\n';
    if (auto* failure = std::get_if<m::Failure>(&validated))
        std::cerr << "semantic compact candidate: " << failure->diagnostic << '\n';
    auto candidate = take<b::SemanticCompactCandidate>(std::move(validated));
    check(bool(host.shutdown()));
    return candidate;
}
void compact_archive_stage(std::string directory, std::string db,
                           m::HostEndpointPolicyQuery query) {
    namespace archive = p::archive_outbox;
    auto key = p::runtime_key::resolve(directory, p::runtime_key::Policy::require_existing);
    check(key.failure.ok() && key.key);
    b::MemoryCheckpoint storage(directory, std::move(*key.key), descriptors());
    auto wait = [](b::MemoryCheckpointAdmission value) {
        check(value.code == b::MemoryCheckpointCode::ok && value.ticket && value.fd >= 0);
        pollfd poller{value.fd, POLLIN, 0};
        check(::poll(&poller, 1, 3000) == 1 && (poller.revents & POLLIN));
    };
    auto reading = storage.begin_restore();
    wait(reading);
    auto restored = storage.take_restore(reading.ticket);
    check(restored.ready && restored.transport.ok() && restored.recovery &&
          restored.recovery->code == b::ColdRestoreCode::prepared &&
          restored.recovery->sequence == 2);
    auto memory = std::move(restored.recovery->memory);
    auto projection = take<pr::CompactProjection>(
        pr::capture_compact_projection(memory->records.get(), memory->cut.get()));
    auto source = b::MemoryArchiveSource{projection.stamp, projection.source_pin};
    auto const run = std::string("private-compact-archive");
    check(storage
              .begin_install_compact_text(&*memory, source, run, "absent-candidate", "{}",
                                          std::string(when))
              .admission.code == b::MemoryCheckpointCode::archive);
    check(storage.begin_compact_archive(&*memory, source, run, "absent-candidate", "UTC").code ==
          b::MemoryCheckpointCode::cut);
    check(memory->cut->open_run(run, &source.stamp) == h::Status::ok);
    check(storage.begin_compact_archive(&*memory, source, run, "absent-candidate", "UTC").code ==
          b::MemoryCheckpointCode::cut);
    auto generated = compact_model_candidate(directory, db, std::move(query), projection, run);
    auto document = std::move(generated.document);
    auto candidate = std::move(generated.value.identity);
    check(memory->cut->ready_run(run, candidate) == h::Status::ok);
    auto active_archive = storage.begin_archive_reconcile(&*memory);
    check(active_archive.code == b::MemoryCheckpointCode::cut &&
          active_archive.cut == h::Status::busy);
    check(storage.begin_compact_archive(&*memory, source, run, "foreign-candidate", "UTC").cut ==
          h::Status::candidate_conflict);
    auto foreign = source;
    foreign.stamp.cut_id += "-wrong";
    check(storage.begin_compact_archive(&*memory, foreign, run, candidate, "UTC").cut ==
          h::Status::stale);
    auto stale_pin = source;
    stale_pin.pin.stamp += "-wrong";
    auto refused = storage.begin_compact_archive(&*memory, stale_pin, run, candidate, "UTC");
    check(refused.code == b::MemoryCheckpointCode::history &&
          refused.history.code == h::TableCode::stale);

    auto wrong_zone =
        storage.begin_compact_archive(&*memory, source, run, candidate, "Not/A-Timezone");
    check(wrong_zone.code == b::MemoryCheckpointCode::history &&
          wrong_zone.history.code == h::TableCode::schema);
    auto nonexistent = std::filesystem::path(directory) / "data/core/history-outbox";
    std::error_code ec;
    check(std::filesystem::exists(nonexistent.parent_path(), ec) && !ec &&
          !std::filesystem::exists(nonexistent, ec) && !ec);
    auto marker = nonexistent.parent_path() / "history-layout.json";
    {
        std::ofstream unfinished(marker);
        unfinished << R"({"schema_version":1,"phase":"prepared"})";
        check(bool(unfinished));
    }
    auto unfinished = storage.begin_compact_archive(&*memory, source, run, candidate, "UTC");
    wait(unfinished);
    auto old_layout = storage.take_compact_archive(unfinished.ticket);
    check(old_layout.ready && old_layout.transport.ok() && old_layout.storage &&
          old_layout.storage->code == archive::Code::invalid && !old_layout.staged &&
          !std::filesystem::exists(nonexistent, ec) && !ec);
    check(std::filesystem::remove(marker, ec) && !ec);
    auto legacy_directory = std::filesystem::path(directory) / "data/conversation-history";
    check(std::filesystem::create_directory(legacy_directory, ec) && !ec);
    auto old_archive = storage.begin_compact_archive(&*memory, source, run, candidate, "UTC");
    wait(old_archive);
    auto legacy_refused = storage.take_compact_archive(old_archive.ticket);
    check(legacy_refused.ready && legacy_refused.transport.ok() && legacy_refused.storage &&
          legacy_refused.storage->code == archive::Code::invalid && !legacy_refused.staged &&
          !std::filesystem::exists(marker, ec) && !ec);
    check(std::filesystem::remove(legacy_directory, ec) && !ec);

    {
        // Private fixture obstruction, not a mocked owner or synthetic receipt.
        std::ofstream obstacle(nonexistent);
        obstacle << "fixture obstruction";
        check(bool(obstacle));
    }
    auto blocked = storage.begin_compact_archive(&*memory, source, run, candidate, "UTC");
    wait(blocked);
    auto failure = storage.take_compact_archive(blocked.ticket);
    check(failure.ready && failure.transport.ok() && failure.storage &&
          failure.storage->code != archive::Code::ok &&
          failure.storage->extent == archive::Extent::not_applied && !failure.staged);
    check(std::filesystem::remove(nonexistent, ec) && !ec);
    std::vector<pr::EpochContribution> authors{
        {{"identity", "system", "", "", 10, 0, true, false, false},
         {"private.identity", "", false, false},
         "next fixture identity",
         {}},
        {{"persona", "developer", "", "", 11, 0, true, false, false},
         {"private.persona", "", false, false},
         "next fixture persona",
         {}}};
    auto next_preamble =
        take<h::FixedPreambleCommit>(pr::prepare_fixed_successor(source.stamp, std::move(authors)));
    auto wrong_preamble = next_preamble;
    wrong_preamble.epoch = "wrong-epoch";
    auto invalid_preamble = storage.begin_compact_archive(&*memory, source, run, candidate, "UTC",
                                                          std::move(wrong_preamble));
    check(invalid_preamble.code == b::MemoryCheckpointCode::history &&
          invalid_preamble.history.code == h::TableCode::schema);
    auto pending =
        storage.begin_compact_archive(&*memory, source, run, candidate, "UTC", next_preamble);
    check(pending.code == b::MemoryCheckpointCode::ok && pending.fd >= 0);
    check(storage.take_compact_archive(pending.ticket + 1).transport.code == p::Code::stale &&
          storage.take_save(pending.ticket).transport.code == p::Code::stale &&
          storage.begin_restore().code == b::MemoryCheckpointCode::busy &&
          storage.begin_save(&*memory, "resident_checkpoint").code ==
              b::MemoryCheckpointCode::busy &&
          storage.begin_compact_archive(&*memory, source, run, candidate, "UTC").code ==
              b::MemoryCheckpointCode::busy &&
          storage.close().code == p::Code::busy);
    wait(pending);
    auto joined = storage.take_compact_archive(pending.ticket);
    check(joined.staged && joined.staged->next_preamble &&
          joined.staged->next_preamble->messages == next_preamble.messages);
    // The returned receipt is detached evidence, not mutable authority.
    // Its alteration cannot substitute the actual staged fixed candidate.
    joined.staged->next_preamble->epoch = "not-authority";
    check(joined.ready && joined.transport.ok() && joined.storage &&
          joined.storage->code == archive::Code::ok &&
          joined.storage->extent == archive::Extent::committed && joined.staged &&
          joined.staged->checkpoint_sequence == 2 &&
          joined.staged->table == projection.epoch.table && joined.staged->run == run &&
          joined.staged->candidate == candidate && joined.staged->cut == source.stamp &&
          joined.staged->source_stamp == source.pin.stamp);
    check(storage.take_compact_archive(pending.ticket).transport.code == p::Code::stale);
    auto header = take<ir::Json>(ir::parse_json(joined.staged->header));
    check(header["compact_op_id"] == run && header["conversation_id"] == source.stamp.incarnation &&
          header["source_stamp"] == source.pin.stamp && header["record_count"] == 4 &&
          header["timezone"] == "UTC");
    check(storage.view().sequence == 2 && memory->records->index().keys.size() == 2);
    check(!pr::validate_compact_source(memory->records.get(), memory->cut.get(), &projection));
    // The actual encrypted archive is readable through the original owner.
    // Staging alone must not retire history or publish a calendar file.
    auto inventory = archive::inventory(directory);
    check(inventory.receipt.code == archive::Code::ok && inventory.names.size() == 1);
    archive::Owner receiver(directory, false);
    auto read = receiver.read(inventory.names.front());
    check(read.receipt.code == archive::Code::ok && read.records.size() == 1);
    auto authored = take<ir::Json>(ir::parse_json(read.records.front().plaintext));
    check(authored["state"] == "prepared" && authored["operation_id"] == run &&
          authored["source_stamp"] == source.pin.stamp && authored["records"].size() == 4 &&
          authored["range_version"] == 1 && authored["range_task_version"] == 1);
    check(std::filesystem::is_regular_file(marker, ec) && !ec);
    std::vector<std::string> contents;
    for (auto const& row : authored["records"]) {
        check(row["conversation_id"] == source.stamp.incarnation && row["archive_op_id"] == run);
        contents.push_back(row["text"].get<std::string>());
    }
    check(contents == std::vector<std::string>{"first question", "private first answer",
                                               "second question", "private second answer"});
    check(!std::filesystem::exists(std::filesystem::path(directory) / "data/conversation-history",
                                   ec) &&
          !ec);
    auto original = memory->records->index().keys;
    auto invalid = storage.begin_install_compact_text(&*memory, source, run, candidate, "{}",
                                                      std::string(when));
    check(!invalid.installed && invalid.candidate_failure &&
          invalid.admission.code == b::MemoryCheckpointCode::history);
    auto modified = document;
    modified.replace(modified.find("was summarized"), std::string_view("was summarized").size(),
                     "is a different summary");
    auto conflict = storage.begin_install_compact_text(&*memory, source, run, candidate, modified,
                                                       std::string(when));
    check(!conflict.installed && conflict.admission.cut == h::Status::candidate_conflict);
    // A different candidate cannot consume the already staged semantic
    // archive, even if its caller copies the current READY identity.
    ir::Replay synthetic{
        {"openai_response"},
        "fixture",
        "fixture-model",
        ir::Json{{"_pal_compaction",
                  {{"version", 1},
                   {"origin", std::string(64, 'a')},
                   {"adapter", "native-assembly.v1:" + std::string(64, 'b')},
                   {"covered_prefix", ir::Json::array()},
                   {"input_token_upper_bound", std::uint64_t(41)}}},
                 {"output", ir::Json::array({{{"type", "compaction"},
                                              {"id", "fixture"},
                                              {"encrypted_content", "SYNTHETIC"}}})}},
        {}};
    auto opaque = take<b::CompactOpaqueCandidate>(b::prepare_compact_opaque(synthetic));
    check(opaque.identity != candidate);
    opaque.identity = candidate;
    auto wrong_kind = storage.begin_install_compact_opaque(&*memory, source, run, candidate,
                                                           std::move(opaque), std::string(when));
    check(!wrong_kind.installed && wrong_kind.admission.cut == h::Status::candidate_conflict);
    synthetic.payload["_pal_compaction"].erase("input_token_upper_bound");
    auto missing = storage.begin_install_compact_opaque(
        &*memory, source, run, candidate, {candidate, std::move(synthetic)}, std::string(when));
    check(!missing.installed && missing.candidate_failure &&
          missing.admission.code == b::MemoryCheckpointCode::history);
    check(memory->records->index().keys == original && memory->cut->read().stamp == source.stamp);
    auto installed = storage.begin_install_compact_text(&*memory, source, run, candidate, document,
                                                        std::string(when));
    check(installed.installed && installed.admission.code == b::MemoryCheckpointCode::ok &&
          installed.cut && installed.cut->generation == source.stamp.generation + 1 &&
          installed.cut->revision == source.stamp.revision + 1 && installed.cut->whole == 1 &&
          installed.retired == std::vector<std::string>{"first", "second"});
    check(memory->records->index().keys.size() == 1 &&
          memory->records->index().keys.front().id == "compact-summary");
    auto record = memory->cut->read_run(run);
    check(record.status == h::Status::ok && record.run &&
          record.run->phase == h::RunPhase::committed &&
          record.run->committed_revision == installed.cut->revision);
    auto committed_epoch =
        take<pr::EpochObservation>(pr::observe_epoch(memory->records.get(), memory->cut.get()));
    check(!committed_epoch.cold() && committed_epoch.epoch == next_preamble.epoch);
    auto fixed = memory->records->preamble_batch(committed_epoch.epoch, committed_epoch.preamble);
    check(bool(fixed.outcome) && fixed.wire &&
          fixed.wire->size() == next_preamble.messages->size());
    for (std::size_t i = 0; i < fixed.wire->size(); ++i)
        check(take<ir::Json>(ir::encode_message(&((*fixed.wire.get())[i]))) ==
              take<ir::Json>(ir::encode_message(&((*next_preamble.messages.get())[i]))));
    auto metadata = memory->metadata->read();
    check(metadata.code == p::memory_metadata::Code::ok && metadata.context_epoch == 1 &&
          metadata.receipts.size() == 1 && metadata.receipts.front().op_id == run &&
          metadata.receipts.front().removed_turn_ids == installed.retired);
    check(storage
              .begin_install_compact_text(&*memory, source, run, candidate, document,
                                          std::string(when))
              .admission.code == b::MemoryCheckpointCode::busy);
    wait(installed.admission);
    auto durable = storage.take_save(installed.admission.ticket);
    check(durable.ready && durable.transport.ok() && durable.reply.failure.ok() &&
          durable.reply.sequence == 3 && storage.view().sequence == 3);
    auto stale = storage.begin_install_compact_text(&*memory, source, run, candidate, document,
                                                    std::string(when));
    check(!stale.installed && stale.admission.code == b::MemoryCheckpointCode::archive);
    // The exact current journal fence must physically be acquired before
    // any archive effect. Another writer holding the core lock is a
    // known not-applied busy refusal, not a retry or partial publish.
    auto exclusive = p::directory(directory, true);
    check(exclusive.failure.ok() && exclusive.value.valid());
    auto locked = storage.begin_archive_reconcile(&*memory);
    wait(locked);
    auto refused_lock = storage.take_archive_reconcile(locked.ticket);
    check(refused_lock.ready && refused_lock.transport.ok() &&
          refused_lock.checkpoint.code == p::Code::busy && !refused_lock.archive &&
          storage.view().sequence == 3 && exclusive.value.close() == 0);
    // A separate private writer advances exactly the same durable journal.
    // The original owner has valid old in-memory membership, but its
    // archive task must refuse the now-stale authenticated head.
    {
        auto external_key =
            p::runtime_key::resolve(directory, p::runtime_key::Policy::require_existing);
        check(external_key.failure.ok() && external_key.key);
        b::MemoryCheckpoint external(directory, std::move(*external_key.key), descriptors());
        auto reading = external.begin_restore();
        wait(reading);
        auto fresh = external.take_restore(reading.ticket);
        check(fresh.ready && fresh.transport.ok() && fresh.recovery &&
              fresh.recovery->sequence == 3 && fresh.recovery->memory);
        auto restored_epoch = take<pr::EpochObservation>(pr::observe_epoch(
            fresh.recovery->memory->records.get(), fresh.recovery->memory->cut.get()));
        check(!restored_epoch.cold() && restored_epoch.epoch == next_preamble.epoch);
        auto restored_fixed =
            fresh.recovery->memory->records->frozen_preamble(restored_epoch.epoch, {});
        check(bool(restored_fixed.outcome) &&
              h::submission_detail::json_equal(
                  &take<ir::Json>(ir::parse_json(restored_fixed.payload))["sources"],
                  &next_preamble.sources));
        auto changed = fresh.recovery->memory->metadata->read();
        changed.background_ids.push_back("private-concurrent-checkpoint");
        check(fresh.recovery->memory->metadata
                  ->replace({changed.context_epoch,
                             std::move(changed.background_ids),
                             std::move(changed.receipts),
                             {}})
                  .code == p::memory_metadata::Code::ok);
        auto saving = external.begin_save(&*fresh.recovery->memory, "resident_checkpoint");
        wait(saving);
        auto saved = external.take_save(saving.ticket);
        check(saved.ready && saved.transport.ok() && saved.reply.failure.ok() &&
              saved.reply.sequence == 4 && external.close().ok());
    }
    auto obsolete = storage.begin_archive_reconcile(&*memory);
    wait(obsolete);
    auto mismatched = storage.take_archive_reconcile(obsolete.ticket);
    check(mismatched.ready && mismatched.transport.ok() &&
          mismatched.checkpoint.code == p::Code::stale && !mismatched.archive &&
          !storage.view().sequence);
    check(storage.begin_archive_reconcile(&*memory).code == b::MemoryCheckpointCode::unobserved);
    check(archive::inventory(directory).names.size() == 1);
    auto reread = storage.begin_restore();
    wait(reread);
    auto reobserved = storage.take_restore(reread.ticket);
    check(reobserved.ready && reobserved.transport.ok() && reobserved.recovery &&
          reobserved.recovery->sequence == 4 && reobserved.recovery->memory);
    memory = std::move(reobserved.recovery->memory);
    // Fail the real calendar directory operation after durable compaction.
    // The authenticated archive stays queued; explicit subsequent join
    // publishes exactly once from the still-current checkpoint.
    auto calendar = std::filesystem::path(directory) / "data/conversation-history";
    {
        std::ofstream obstacle(calendar);
        obstacle << "fixture calendar obstruction";
        check(bool(obstacle));
    }
    auto failing = storage.begin_archive_reconcile(&*memory);
    check(failing.code == b::MemoryCheckpointCode::ok && storage.close().code == p::Code::busy &&
          storage.begin_save(&*memory, "resident_checkpoint").code ==
              b::MemoryCheckpointCode::busy &&
          storage.take_archive_reconcile(failing.ticket + 1).transport.code == p::Code::stale);
    wait(failing);
    auto failed = storage.take_archive_reconcile(failing.ticket);
    check(failed.ready && failed.transport.ok() && failed.checkpoint.ok() && failed.archive &&
          failed.archive->stage != archive::ReconcileStage::complete &&
          archive::inventory(directory).names.size() == 1);
    check(std::filesystem::remove(calendar, ec) && !ec);
    auto publishing = storage.begin_archive_reconcile(&*memory);
    wait(publishing);
    auto completed = storage.take_archive_reconcile(publishing.ticket);
    if (completed.archive && completed.archive->stage != archive::ReconcileStage::complete) {
        std::cerr << "archive reconcile stage " << static_cast<int>(completed.archive->stage)
                  << " receipt " << static_cast<int>(completed.archive->receipt.code) << '\n';
        for (auto const& attempt : completed.archive->joined)
            std::cerr << "archive task " << static_cast<int>(attempt.receipt.stage) << " outbox "
                      << static_cast<int>(attempt.receipt.outbox.code) << " system "
                      << attempt.receipt.outbox.system << " ranges "
                      << static_cast<int>(attempt.receipt.ranges.stage) << " refusal "
                      << static_cast<int>(attempt.receipt.ranges.refusal.code) << " system "
                      << attempt.receipt.ranges.refusal.system << '\n';
    }

    check(completed.ready && completed.transport.ok() && completed.checkpoint.ok() &&
          completed.archive && completed.archive->stage == archive::ReconcileStage::complete &&
          completed.archive->receipt.code == archive::Code::ok &&
          completed.archive->joined.size() == 1 && archive::inventory(directory).names.empty());
    check(storage.take_archive_reconcile(publishing.ticket).transport.code == p::Code::stale);
    std::vector<std::pair<std::string, std::string>> daily;
    std::set<std::string> daily_ids;
    for (auto const& range : header["ranges"]) {
        auto path = range["path"].get<std::string>();
        std::ifstream file(path);
        check(bool(file));
        std::string bytes{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
        daily.emplace_back(path, bytes);
        std::size_t offset = 0;
        while (offset < bytes.size()) {
            auto end = bytes.find('\n', offset);
            check(end != bytes.npos);
            auto row = take<ir::Json>(
                ir::parse_json(std::string_view(bytes).substr(offset, end - offset)));
            offset = end + 1;
            if (row.find("type") == row.end() || row["type"] != "message")
                continue;
            check(row["archive_op_id"] == run &&
                  row["conversation_id"] == source.stamp.incarnation);
            check(daily_ids.insert(row["message_id"].get<std::string>()).second);
        }
    }
    check(daily_ids == std::set<std::string>{"first-user", "first-assistant", "second-user",
                                             "second-assistant"});
    auto repeated = storage.begin_archive_reconcile(&*memory);
    wait(repeated);
    auto no_change = storage.take_archive_reconcile(repeated.ticket);
    check(no_change.ready && no_change.transport.ok() && no_change.checkpoint.ok() &&
          no_change.archive && no_change.archive->stage == archive::ReconcileStage::complete &&
          no_change.archive->joined.empty());
    for (auto const& [path, bytes] : daily) {
        std::ifstream file(path);
        check(std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()) ==
              bytes);
    }
    check(storage.view().sequence == 4 && storage.close().ok());
    auto recovered = b::read_cold_restore(directory, descriptors());
    check(recovered.code == b::ColdRestoreCode::prepared && recovered.sequence == 4 &&
          recovered.memory && recovered.memory->records->index().keys.size() == 1 &&
          recovered.memory->cut->read().stamp == installed.cut);
    auto summary = recovered.memory->records->summary_identity();
    check(bool(summary.outcome) && summary.value.turn_id == "compact-summary" &&
          summary.value.source_id == "compact-summary:" + run);
    auto shown = recovered.memory->records->read_summary(
        summary.value.turn_id, summary.value.source_id, {summary.value.token});
    check(bool(shown.outcome) &&
          shown.rendered.find("Private fixture dialogue was summarized.") != shown.rendered.npos);
    auto summary_meta = take<ir::Json>(ir::parse_json(shown.metadata));
    check(summary_meta["conversation_history"]["compact_op_id"] == run &&
          summary_meta["schema"] == "pal.compaction.continuity.v1");
    auto cold_meta = recovered.memory->metadata->read();
    check(cold_meta.code == p::memory_metadata::Code::ok && cold_meta.context_epoch == 1 &&
          cold_meta.receipts.size() == 1 &&
          cold_meta.receipts.front().source_stamp == source.pin.stamp);
}

void persisted_dialogue(std::string directory, std::string db, std::string image) {
    Consumer consumer;
    auto root = std::filesystem::path(image).parent_path();
    auto artifact = [&](std::string name) {
        return m::ColdImageArtifact{name, (root / ("pal_model_" + name + ".so")).string(),
                                    "fixture-v1"};
    };
    m::HostEndpointPolicyQuery query;
    query.shapes = {artifact("openai_completion")};
    query.assemblies = {artifact("default_assembly")};
    query.strategies = {artifact("common_strategies")};
    query.selections = {{"fixture-offline", "default_assembly", "common_strategies", "", true},
                        {"mirror-offline", "default_assembly", "common_strategies", "", true}};
    for (unsigned round = 0; round < 2; ++round) {
        auto key =
            p::runtime_key::resolve(directory, round ? p::runtime_key::Policy::require_existing
                                                     : p::runtime_key::Policy::create_if_pristine);
        check(key.failure.ok() && key.key);
        b::DialogueOwner owner(directory, std::move(*key.key), descriptors(), 4);
        auto started = take<b::DialogueStarted>(consumer.finish(&owner, owner.start()));
        check(started.restored == bool(round) && started.sequence == round);
        if (!round) {
            auto empty = take<b::DialogueFault>(owner.capture_compact());
            check(empty.code == b::DialogueCode::history);
        } else {
            auto restored = take<pr::CompactProjection>(owner.capture_compact());
            check(restored.stamp.whole == 1 && restored.source.ids.size() == 3 &&
                  restored.successor.value && restored.successor.value->ids.size() == 1);
        }

        check(std::holds_alternative<m::Joined>(take<m::CloseResult>(
            owner.configure_secret_store({directory, "fixture", "fixture-host"}))));
        check(bool(control<m::settings::Reply>(consumer, owner, m::settings::Configure{db})));
        auto committed = take<m::HostCatalogReceipt>(
            take<m::HostPersistedCatalogueReceipt>(owner.configure_persisted({0, query})));
        check(committed.code == m::HostCatalogCode::ok && committed.generation == 1 &&
              committed.count == 2);
        auto captured = control<m::HostCatalogueSettingsReceipt>(
            consumer, owner, m::HostCatalogueSettingsQuery{1, false, std::string(when)});
        check(captured.code == m::HostCatalogCode::ok && captured.setting.view &&
              captured.setting.view->active == (round ? "mirror-offline" : "fixture-offline") &&
              captured.setting.view->effort == (round ? "low" : "off"));
        if (!round) {
            auto effort = control<m::HostCatalogueEffortReceipt>(
                consumer, owner, m::HostCatalogueEffortCommit{1, {}, "high", std::string(when)});
            check(effort.code == m::HostCatalogCode::ok && effort.setting.storage &&
                  setting(db, "think_level:fixture-offline") == "high");
        }
        auto binding = control<m::HostCatalogueBindingReceipt>(
            consumer, owner, m::HostCatalogueRouteQuery{1, {}, false});
        check(binding.code == m::HostCatalogCode::ok && binding.binding &&
              binding.binding->endpoint == (round ? "mirror-offline" : "fixture-offline"));
        auto request = input(owner, 1, round ? "second" : "first",
                             round ? "second question" : "first question", false);
        request.policy.endpoint = binding.binding->endpoint;
        request.policy.digest = binding.binding->digest;
        successful(take<b::DialogueTurn>(consumer.finish(&owner, owner.begin(std::move(request)))),
                   round + 1, round ? "private second answer" : "private first answer");
        // This actual native owner exposes its stable preamble and frozen
        // left as sealed ranges. No Python DTO, JSON spelling or provider
        // request is needed to obtain the compact source.
        auto compact = take<pr::CompactProjection>(owner.capture_compact());
        check(compact.stamp.whole == round + 1 && compact.stamp.intra == 0 &&
              compact.source.ids.size() == 1 + 2 * (round + 1) && compact.source.leading == 1 &&
              compact.source.raw && compact.source.wire && compact.source_pin.value &&
              compact.source_pin.value->turns.size() == round + 1 && compact.successor.value &&
              compact.successor.value->ids.size() == 1);
        auto const& first = compact.source_pin.value->turns.front().messages.base->locate(0).batch;
        check(compact.source.raw->slices().size() >= 2 &&
              compact.source.raw->slices()[1].messages().front().parts.data() ==
                  first->front().parts.data() &&
              compact.source.raw->slices()[0].identity().matches(
                  compact.successor.value->raw->slices()[0]));
        auto repeated = take<pr::CompactProjection>(owner.capture_compact());
        check(repeated.source.ids == compact.source.ids && repeated.stamp == compact.stamp &&
              repeated.source.raw->slices()[0].identity().matches(compact.source.raw->slices()[0]));

        if (!round) {
            auto target = control<m::HostCatalogueBindingReceipt>(
                consumer, owner, m::HostCatalogueRouteQuery{1, "mirror-offline", false});
            check(target.code == m::HostCatalogCode::ok && target.binding);
            auto proposal = switch_request(owner, 1, 'c', "low");
            proposal.endpoint = target.binding->endpoint;
            proposal.digest = target.binding->digest;
            auto advised = take<b::DialogueControlReceipt>(
                consumer.finish(&owner, owner.control(std::move(proposal))));
            check(advised.confirmable && !advised.confirmation_refusal);
            selected(consumer, owner, advised.ticket, "mirror-offline", "low");
        }
        check(owner.close().closed);
    }
    auto saved = b::read_cold_restore(directory, descriptors());
    check(saved.code == b::ColdRestoreCode::prepared && saved.sequence == 2 && saved.memory &&
          saved.memory->records->index().keys.size() == 2);
    // A private restored table with a cold cut at the first whole record
    // exercises L/R separation; the real restored cut remains untouched.
    auto current = saved.memory->cut->read();
    check(current.status == h::Status::ok && current.stamp && current.stamp->whole == 2);
    auto partial = *current.stamp;
    partial.whole = 1;
    partial.cut_id = "fixture-left-only";
    h::CutAuthority cut(partial);
    auto left = take<pr::CompactProjection>(
        pr::capture_compact_projection(saved.memory->records.get(), &cut));
    check(left.source.ids.size() == 3 && left.successor.value &&
          left.successor.value->ids.size() == 3 && left.source.ids[1] == "first-user" &&
          left.source.ids[2] == "first-assistant" &&
          left.successor.value->ids[1] == "second-user" &&
          left.successor.value->ids[2] == "second-assistant");
    check(!pr::validate_compact_source(saved.memory->records.get(), &cut, &left));
    auto token = saved.memory->records->lookup("first");
    check(bool(token.outcome));
    auto row = saved.memory->records->read("first", token.token);
    check(bool(row.outcome));
    auto metadata_edit = take<ir::Json>(ir::parse_json(row.payload));
    metadata_edit["metadata"]["compact-fixture-edit"] = true;
    metadata_edit["revision"] = metadata_edit["revision"].get<std::uint64_t>() + 1;
    auto changed =
        saved.memory->records->prepare(h::TableChange::replace, {{metadata_edit.dump()}});
    check(bool(changed.outcome) && bool(saved.memory->records->publish(changed.ticket)));
    auto message_only = saved.memory->records->validate_frozen_span(
        left.source_pin, {partial.whole, partial.intra}, left.source_pin.stamp);
    auto complete = saved.memory->records->validate_owned_compact_span(left.source_pin, partial);
    check(bool(message_only.outcome) && message_only.seen && bool(complete.outcome) &&
          !complete.seen);
    auto stale_header = pr::validate_compact_source(saved.memory->records.get(), &cut, &left);
    check(stale_header && stale_header->code == h::TableCode::stale);
    left = take<pr::CompactProjection>(
        pr::capture_compact_projection(saved.memory->records.get(), &cut));
    check(!pr::validate_compact_source(saved.memory->records.get(), &cut, &left));

    auto next = partial;
    next.cut_id = "fixture-left-promoted";
    ++next.revision;
    next.whole = 2;
    auto promote = cut.prepare(h::Change::promote, &partial, next);
    check(promote.status == h::Status::ok && cut.publish(promote.ticket).status == h::Status::ok);
    auto stale = pr::validate_compact_source(saved.memory->records.get(), &cut, &left);
    check(stale && stale->code == h::TableCode::stale);
    // Native table candidate (separate detached fixture) preserves the
    // retained right record and exact token rather than rebuilding R.
    h::CutAuthority partial_cut(partial);
    auto frozen = take<pr::CompactProjection>(
        pr::capture_compact_projection(saved.memory->records.get(), &partial_cut));
    auto right = saved.memory->records->lookup("second");
    check(bool(right.outcome));
    auto retained = saved.memory->records->read("second", right.token);
    ir::Message direct{ir::Role::assistant, {ir::Text{"Fixture left summary"}}, "direct-summary"};
    direct.semantic_kind = "runtime_context_summary";
    auto seed = take<ir::MessageBatch>(ir::NativeValues::seal_messages({std::move(direct)}));
    auto replacement = saved.memory->records->prepare_owned_compact_install(
        frozen.source_pin, partial,
        {"compact-summary", h::TurnState::settled, 0, ir::Json::object(),
         h::MessageSeries(std::move(seed))},
        false);
    check(bool(replacement.outcome) && replacement.retired == std::vector<std::string>{"first"} &&
          bool(saved.memory->records->publish(replacement.ticket)));
    check(saved.memory->records->lookup("second").token.value == right.token.value &&
          saved.memory->records->read("second", right.token).payload == retained.payload &&
          saved.memory->records->index().keys.size() == 2);
    compact_archive_stage(directory, db, query);
    // Actual independent Model/Prompt/History owner resumes the compacted
    // encrypted history, retaining the selected endpoint and effort.
    auto key = p::runtime_key::resolve(directory, p::runtime_key::Policy::require_existing);
    check(key.failure.ok() && key.key);
    b::DialogueOwner owner(directory, std::move(*key.key), descriptors(), 4);
    auto started = take<b::DialogueStarted>(consumer.finish(&owner, owner.start()));
    check(started.restored && started.sequence == 4);
    check(std::holds_alternative<m::Joined>(take<m::CloseResult>(
        owner.configure_secret_store({directory, "fixture", "fixture-host"}))));
    check(bool(control<m::settings::Reply>(consumer, owner, m::settings::Configure{db})));
    auto committed = take<m::HostCatalogReceipt>(
        take<m::HostPersistedCatalogueReceipt>(owner.configure_persisted({0, query})));
    check(committed.code == m::HostCatalogCode::ok && committed.generation == 1);
    auto captured = control<m::HostCatalogueSettingsReceipt>(
        consumer, owner, m::HostCatalogueSettingsQuery{1, false, std::string(when)});
    check(captured.code == m::HostCatalogCode::ok && captured.setting.view &&
          captured.setting.view->active == "mirror-offline" &&
          captured.setting.view->effort == "low");
    auto binding = control<m::HostCatalogueBindingReceipt>(
        consumer, owner, m::HostCatalogueRouteQuery{1, {}, false});
    check(binding.code == m::HostCatalogCode::ok && binding.binding);
    auto target = control<m::HostCatalogueBindingReceipt>(
        consumer, owner, m::HostCatalogueRouteQuery{1, "fixture-offline", false});
    check(target.code == m::HostCatalogCode::ok && target.binding);
    auto proposal = switch_request(owner, 1, 'a', "low");
    proposal.endpoint = target.binding->endpoint;
    proposal.digest = target.binding->digest;
    auto advised = take<b::DialogueControlReceipt>(
        consumer.finish(&owner, owner.control(std::move(proposal))));
    check(advised.confirmable && !advised.confirmation_refusal);
    auto request = input(owner, 1, "third", "third question", false);
    request.policy.endpoint = binding.binding->endpoint;
    request.policy.digest = binding.binding->digest;
    successful(take<b::DialogueTurn>(consumer.finish(&owner, owner.begin(std::move(request)))), 5,
               "private third answer");
    check(owner.close().closed);
}
void paid_compact_dialogue(std::string directory, std::string db, std::string image,
                           std::string outcome) {
    Consumer consumer;
    auto roster = descriptors();
    roster.replay_shapes = {"openai_response"};
    auto root = std::filesystem::path(image).parent_path();
    auto artifact = [&](std::string name) {
        return m::ColdImageArtifact{name, (root / ("pal_model_" + name + ".so")).string(),
                                    "paid-private-fixture"};
    };
    m::HostEndpointPolicyQuery query;
    query.shapes = {artifact("openai_response")};
    query.assemblies = {artifact("fixture_paid_assembly")};
    query.strategies = {artifact("common_strategies")};
    query.selections = {
        {"fixture-offline", "fixture_paid_assembly", "common_strategies", "", true}};
    auto configure = [&](b::DialogueOwner& owner) {
        check(std::holds_alternative<m::Joined>(take<m::CloseResult>(
            owner.configure_secret_store({directory, "fixture", "fixture-host"}))));
        check(bool(control<m::settings::Reply>(consumer, owner, m::settings::Configure{db})));
        auto committed = take<m::HostCatalogReceipt>(
            take<m::HostPersistedCatalogueReceipt>(owner.configure_persisted({0, query})));
        check(committed.code == m::HostCatalogCode::ok && committed.generation == 1);
        auto settings = control<m::HostCatalogueSettingsReceipt>(
            consumer, owner, m::HostCatalogueSettingsQuery{1, false, std::string(when)});
        check(settings.code == m::HostCatalogCode::ok && settings.setting.view &&
              settings.setting.view->active == "fixture-offline");
        return control<m::HostCatalogueBindingReceipt>(consumer, owner,
                                                       m::HostCatalogueRouteQuery{1, {}, false});
    };
    auto wait_due = [](double deadline) {
        auto now =
            std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch())
                .count();
        std::this_thread::sleep_for(
            std::chrono::duration<double>(std::max(0., deadline - now) + .035));
    };
    bool installed = outcome == "success" || outcome == "too-late";
    {
        auto key = p::runtime_key::resolve(directory, p::runtime_key::Policy::create_if_pristine);
        check(key.failure.ok() && key.key);
        b::DialogueOwner owner(directory, std::move(*key.key), roster, 4);
        check(take<b::DialogueStarted>(consumer.finish(&owner, owner.start())).sequence == 0);
        auto route = configure(owner);
        check(bool(route.binding));
        auto request = input(owner, 1, "first", "first private paid question", false);
        request.policy.endpoint = route.binding->endpoint;
        request.policy.digest = route.binding->digest;
        successful(take<b::DialogueTurn>(consumer.finish(&owner, owner.begin(std::move(request)))),
                   1, "answer 1");
        auto observed = control<m::HostCacheConfigurationObservation>(
            consumer, owner, m::cache_configuration::Command{});
        auto initial = take<m::keepalive::DeadlinePlan>(std::move(*observed.paid_deadline));
        check(initial.action == m::keepalive::Decision::heartbeat && initial.key.turn == "first");
        wait_due(initial.notice_at);
        auto renewal = take<m::PaidHeartbeatReceipt>(
            consumer.finish(&owner, owner.paid_heartbeat({initial.key, initial.expires_at})));
        check(renewal.code == m::PaidHeartbeatCode::renewed);
        auto renewed = control<m::HostCacheConfigurationObservation>(
            consumer, owner, m::cache_configuration::Command{});
        auto next = take<m::keepalive::DeadlinePlan>(std::move(*renewed.paid_deadline));
        check(next.action == m::keepalive::Decision::compact && next.key == initial.key);
        wait_due(next.notice_at);
        m::budget::PaidHotCompact hot{next.key, next.expires_at};
        // Actual HumanSession profile read joins before acknowledging a
        // cancellation. A foreign deadline cannot cancel this continuation.
        {
            class ProfileJoiner final : public b::IdentityReceiptJoiner {
              public:
                int wait_identity(int fd) override {
                    return wait_identity_fixture(fd);
                }
            } joiner;
            b::HumanDialogueSession session({64, 16, 3000, 3000});
            check(session.configure_identity(db, {}) &&
                  session.initialize_identity(false, &joiner) && session.activate(1));
            auto foreign = hot;
            ++foreign.key.anchor.catalogue;
            check(
                take<b::HumanFailed>(
                    take<b::HumanResidentReply>(session.begin_resident_hot_compact(foreign)).reply)
                    .stage == b::HumanError::not_ready);
            auto query = take<b::HumanResidentQuery>(session.begin_resident_hot_compact(hot));
            check(std::holds_alternative<b::IdentityPromptRead>(query.input));
            check(take<b::HumanFailed>(
                      take<b::HumanResidentReply>(session.begin_resident_hot_compact(hot)).reply)
                      .stage == b::HumanError::not_ready);
            auto observed = owner.epoch();
            auto prepared = session.resume_resident_control(std::move(query.next),
                                                            b::IdentityPromptRead{}, observed);
            auto waiting = take<b::HumanResidentQuery>(std::move(prepared));
            auto read = take<b::IdentityPromptWait>(waiting.input);
            auto* continuation = std::get_if<b::HumanProfileRead>(&waiting.next);
            check(continuation && !continuation->cancel_hot(foreign) &&
                  continuation->cancel_hot(hot));
            auto cancelled = take<b::HumanResidentReply>(session.resume_resident_control(
                std::move(waiting.next),
                b::IdentityPromptWake{read, wait_identity_fixture(read.fd)}, observed));
            auto report = take<b::DialogueCompactReport>(std::move(cancelled.reply));
            check(report.ready && report.cancelled && !report.installed && !report.checkpoint &&
                  !report.failure && report.extent == m::Extent::not_submitted &&
                  std::holds_alternative<b::KeepDialogueRecipe>(cancelled.recipe));
            // A fresh exact read returns the typed work, not a fabricated slash
            // command. This test retires it before admitting the Dialogue step.
            auto next_query = take<b::HumanResidentQuery>(session.begin_resident_hot_compact(hot));
            auto next_prepared = session.resume_resident_control(std::move(next_query.next),
                                                                 b::IdentityPromptRead{}, observed);
            auto next_waiting = take<b::HumanResidentQuery>(std::move(next_prepared));
            auto next_read = take<b::IdentityPromptWait>(next_waiting.input);
            auto compact = take<b::HumanResidentQuery>(session.resume_resident_control(
                std::move(next_waiting.next),
                b::IdentityPromptWake{next_read, wait_identity_fixture(next_read.fd)}, observed));
            auto input = take<b::DialogueCompactInput>(std::move(compact.input));
            check(input.hot_compact == hot && input.next_authors && !input.next_authors->empty() &&
                  session.abandon_resident_control() && session.close());
        }
        b::DialogueCompactInput work{"paid-compact",
                                     std::string(when),
                                     "UTC",
                                     1,
                                     {64,
                                      {},
                                      {},
                                      {},
                                      ir::ThinkingSelection::configured,
                                      {m::policy::Configured::unresolved, {}}},
                                     {0, 0, 0, 16, 0, 0, false, false, true, true},
                                     3000};
        work.hot_compact = hot;
        work.next_authors = std::vector<pr::EpochContribution>{
            {{"identity", "system", "", "", 0, 0, true, false, false},
             {"private.identity", "", false, false},
             std::string("native updated prompt"),
             {}}};
        auto wrong = work;
        wrong.hot_compact->key.turn = "wrong-turn";
        check(take<b::DialogueFault>(owner.compact(std::move(wrong))).code ==
              b::DialogueCode::stale);
        auto step = owner.compact(std::move(work));
        bool cancelled = false;
        while (auto* waiting = std::get_if<b::DialogueWait>(&step)) {
            auto foreign = hot;
            ++foreign.key.carrier;
            check(owner.cancel_hot_compact(std::move(foreign)) == b::DialogueHotCancel::stale);
            if (!cancelled && ((outcome == "cancel-opening" &&
                                waiting->ticket.operation == b::DialogueOperation::compact_open) ||
                               (outcome == "cancel-joining" &&
                                waiting->ticket.operation == b::DialogueOperation::compact_join))) {
                check(owner.cancel_hot_compact(hot) == b::DialogueHotCancel::accepted);
                cancelled = true;
            }
            if (outcome == "too-late" &&
                waiting->ticket.operation == b::DialogueOperation::compact_archive)
                check(owner.cancel_hot_compact(hot) == b::DialogueHotCancel::too_late);
            step = consumer.next(owner, *waiting);
        }
        if (auto* refused = std::get_if<b::DialogueFault>(&step))
            std::cerr << "paid compact dialogue refusal " << static_cast<int>(refused->code)
                      << "\n";
        auto receipt = take<b::DialogueCompactReport>(std::move(step));
        if (receipt.failure) {
            std::cerr << "paid compact dialogue failure " << static_cast<int>(receipt.failure->code)
                      << "\n";
            if (auto* failed = std::get_if<m::Failure>(&receipt.failure->evidence))
                std::cerr << failed->diagnostic << "\n";
            if (auto* prepared =
                    std::get_if<m::HostCataloguePrepared>(&receipt.failure->evidence)) {
                std::cerr << "paid compact preparation "
                          << static_cast<int>(prepared->admission.code) << " hot "
                          << (prepared->hot_compact ? static_cast<int>(*prepared->hot_compact) : -1)
                          << "\n";
                if (prepared->prepared)
                    std::cerr << prepared->prepared->budget.count.plan.measured.diagnostic << "\n";
                if (prepared->failure)
                    std::cerr << prepared->failure->diagnostic << "\n";
            }
        }
        if (receipt.candidate_failure)
            std::cerr << "paid compact candidate failure " << receipt.candidate_failure->diagnostic
                      << "\n";
        check(receipt.ready && receipt.installed == installed && !receipt.cleanup &&
              !receipt.failure && receipt.cancelled == !installed);
        if (installed) {
            check(receipt.extent == m::Extent::submitted && receipt.checkpoint &&
                  receipt.checkpoint->reply.sequence == 2 && receipt.reconciliation &&
                  receipt.reconciliation->archive &&
                  receipt.reconciliation->archive->stage ==
                      p::archive_outbox::ReconcileStage::complete);
        } else {
            check(cancelled && !receipt.checkpoint &&
                  receipt.extent == (outcome == "cancel-opening" ? m::Extent::not_submitted
                                                                 : m::Extent::submitted));
        }
        check(owner.cancel_hot_compact(hot) == b::DialogueHotCancel::stale && owner.close().closed);
    }
    {
        auto key = p::runtime_key::resolve(directory, p::runtime_key::Policy::require_existing);
        check(key.failure.ok() && key.key);
        b::DialogueOwner owner(directory, std::move(*key.key), roster, 4);
        auto restored = take<b::DialogueStarted>(consumer.finish(&owner, owner.start()));
        check(restored.restored && restored.sequence == (installed ? 2u : 1u));
        if (installed) {
            auto route = configure(owner);
            auto request = input(owner, 1, "next", "next private question", false);
            request.policy.endpoint = route.binding->endpoint;
            request.policy.digest = route.binding->digest;
            successful(
                take<b::DialogueTurn>(consumer.finish(&owner, owner.begin(std::move(request)))), 3,
                "answer 2");
        }
        check(owner.close().closed);
    }
    std::cout << "native paid compact dialogue passed\n";
}

void owner_compact_recovery(std::string directory, std::string db, std::string image,
                            bool checklist = false, bool personal_epoch = false) {
    namespace archive = p::archive_outbox;
    Consumer consumer;
    auto roster = checklist ? passive_descriptors() : descriptors();
    if (personal_epoch)
        roster.passive_artifacts = b::PassiveArtifactDatabase{db};
    const std::uint64_t base = checklist ? 1 : 0;
    if (checklist) {
        auto created =
            p::runtime_key::resolve(directory, p::runtime_key::Policy::create_if_pristine);
        check(created.failure.ok() && created.key);
        private_head(directory, false, true);
    }
    auto verify_modules = [&](std::uint64_t sequence) {
        if (checklist)
            verify_passive(directory, sequence);
    };
    auto root = std::filesystem::path(image).parent_path();
    auto artifact = [&](std::string name) {
        return m::ColdImageArtifact{name, (root / ("pal_model_" + name + ".so")).string(),
                                    "fixture-v1"};
    };
    m::HostEndpointPolicyQuery query;
    query.shapes = {artifact("openai_completion")};
    query.assemblies = {artifact("default_assembly")};
    query.strategies = {artifact("common_strategies")};
    query.selections = {{"fixture-offline", "default_assembly", "common_strategies", "", true},
                        {"mirror-offline", "default_assembly", "common_strategies", "", true}};
    auto configure = [&](b::DialogueOwner& owner) {
        check(std::holds_alternative<m::Joined>(take<m::CloseResult>(
            owner.configure_secret_store({directory, "fixture", "fixture-host"}))));
        check(bool(control<m::settings::Reply>(consumer, owner, m::settings::Configure{db})));
        auto committed = take<m::HostCatalogReceipt>(
            take<m::HostPersistedCatalogueReceipt>(owner.configure_persisted({0, query})));
        check(committed.code == m::HostCatalogCode::ok && committed.generation == 1);
        auto settings = control<m::HostCatalogueSettingsReceipt>(
            consumer, owner, m::HostCatalogueSettingsQuery{1, false, std::string(when)});
        check(settings.code == m::HostCatalogCode::ok && settings.setting.view &&
              settings.setting.view->active == "fixture-offline");
        return control<m::HostCatalogueBindingReceipt>(consumer, owner,
                                                       m::HostCatalogueRouteQuery{1, {}, false});
    };
    if (personal_epoch) {
        namespace ps = b::personal_semantics;
        constexpr auto quote = "I work at Example Labs.";
        constexpr auto card = "Works at Example Labs.";
        auto submit = [&](b::DialogueOwner& owner, const m::HostCatalogueBindingReceipt& route,
                          std::string id, std::string text) {
            auto request = input(owner, 1, std::move(id), std::move(text), false);
            request.policy.endpoint = route.binding->endpoint;
            request.policy.digest = route.binding->digest;
            return take<b::DialogueTurn>(consumer.finish(&owner, owner.begin(std::move(request))));
        };
        {
            auto key =
                p::runtime_key::resolve(directory, p::runtime_key::Policy::create_if_pristine);
            check(key.failure.ok() && key.key);
            b::DialogueOwner owner(directory, std::move(*key.key), roster, 4);
            check(take<b::DialogueStarted>(consumer.finish(&owner, owner.start())).sequence == 0);
            auto route = configure(owner);
            check(bool(route.binding));
            successful(submit(owner, route, "first", quote), 1, "private first answer");
            ps::Store profile(db);
            check(bool(profile));
            sqlite3* raw = nullptr;
            check(sqlite3_open(db.c_str(), &raw) == SQLITE_OK);
            pal::native_v1::sqlite::Database writer(raw);
            auto sql = [&](char const* query) {
                check(sqlite3_exec(writer.get(), query, nullptr, nullptr, nullptr) == SQLITE_OK);
            };
            // Permit archive/checkpoint writes and staging; fail only SQLite promotion.
            sql("CREATE TRIGGER fail_personal_promotion BEFORE INSERT ON personal_semantic_profile "
                "BEGIN SELECT RAISE(ABORT,'fixture promotion failure'); END");
            b::DialogueCompactInput work{"profile-compact",
                                         std::string(when),
                                         "UTC",
                                         1,
                                         {64,
                                          {},
                                          {},
                                          {},
                                          ir::ThinkingSelection::configured,
                                          {m::policy::Configured::unresolved, {}}},
                                         {0, 0, 0, 16, 0, 0, false, false, true, true},
                                         3000};
            work.next_authors = std::vector<pr::EpochContribution>{
                {{"identity", "system", "", "", 0, 0, true, false, false},
                 {"private.identity", "", false, false},
                 std::string("native fixed prompt"),
                 {}}};
            auto result = take<b::DialogueCompactReport>(
                consumer.finish(&owner, owner.compact(std::move(work))));
            check(result.ready && result.installed && profile.read()->revision == 0);
            auto pending = profile.pending();
            check(pending && pending->proposal.text == card);
            auto before = take<pr::EpochObservation>(owner.epoch());
            check(before.epoch == pending->epoch);
            auto offer = take<b::DialogueResetOffer>(owner.offer_reset());
            check(
                take<b::DialogueFault>(owner.reset({offer.ticket, "blocked-reset", "UTC"})).code ==
                b::DialogueCode::storage);
            check(take<pr::EpochObservation>(owner.epoch()).same(&before));
            check(profile.pending() && profile.read()->revision == 0);

            sql("DROP TRIGGER fail_personal_promotion");
            offer = take<b::DialogueResetOffer>(owner.offer_reset());
            auto reset = take<b::DialogueResetReport>(
                consumer.finish(&owner, owner.reset({offer.ticket, "retry-reset", "UTC"})));
            check(reset.ready && reset.published && !reset.personal_cleared);
            check(!profile.pending() && profile.read()->revision == 1 &&
                  profile.read()->text == card);
            check(owner.close().closed);
        }
        {
            auto key = p::runtime_key::resolve(directory, p::runtime_key::Policy::require_existing);
            check(key.failure.ok() && key.key);
            b::DialogueOwner owner(directory, std::move(*key.key), roster, 4);
            auto started = take<b::DialogueStarted>(consumer.finish(&owner, owner.start()));
            check(started.restored && take<pr::EpochObservation>(owner.epoch()).cold());
            auto route = configure(owner);
            check(bool(route.binding));
            successful(submit(owner, route, "after", "Who am I?"), started.sequence + 1,
                       "private second answer");
            check(owner.close().closed);
        }
        return;
    }
    auto calendar = std::filesystem::path(directory) / "data/conversation-history";
    {
        auto key = p::runtime_key::resolve(directory, p::runtime_key::Policy::create_if_pristine);
        check(key.failure.ok() && key.key);
        b::DialogueOwner owner(directory, std::move(*key.key), roster, 4);
        check(take<b::DialogueStarted>(consumer.finish(&owner, owner.start())).sequence == base);
        auto route = configure(owner);
        check(bool(route.binding));
        auto request = input(owner, 1, "first", "first question", false);
        request.policy.endpoint = route.binding->endpoint;
        request.policy.digest = route.binding->digest;
        successful(take<b::DialogueTurn>(consumer.finish(&owner, owner.begin(std::move(request)))),
                   base + 1, "private first answer");
        verify_modules(base + 1);
        auto step = owner.compact({"owner-compact-recovery",
                                   std::string(when),
                                   "UTC",
                                   1,
                                   {64,
                                    {},
                                    {},
                                    {},
                                    ir::ThinkingSelection::configured,
                                    {m::policy::Configured::unresolved, {}}},
                                   {0, 0, 0, 16, 0, 0, false, false, true, true},
                                   3000});
        bool obstructed = false;
        while (auto* waiting = std::get_if<b::DialogueWait>(&step)) {
            check(take<b::DialogueFault>(owner.capture_compact()).code == b::DialogueCode::busy);
            if (waiting->ticket.operation == b::DialogueOperation::compact_save) {
                check(!obstructed);
                // Stage already joined and installation admitted. Obstruct only
                // the real subsequent calendar publication, not the checkpoint.
                std::ofstream obstacle(calendar);
                obstacle << "fixture obstruction";
                check(bool(obstacle));
                obstructed = true;
            }
            step = consumer.next(owner, *waiting);
        }
        auto receipt = take<b::DialogueCompactReport>(std::move(step));
        check(obstructed && receipt.installed && !receipt.ready && receipt.failure &&
              !receipt.cleanup && receipt.joined && receipt.checkpoint &&
              receipt.checkpoint->transport.ok() && receipt.checkpoint->reply.failure.ok() &&
              receipt.checkpoint->reply.sequence == base + 2 && receipt.reconciliation &&
              receipt.reconciliation->archive &&
              receipt.reconciliation->archive->stage != archive::ReconcileStage::complete);
        check(archive::inventory(directory).names.size() == 1);
        check(owner.close().closed);
        verify_modules(base + 2);
    }
    // The first restart cannot report Ready while the actual archive debt
    // remains blocked. Its structured startup fault retains reconciliation.
    {
        auto key = p::runtime_key::resolve(directory, p::runtime_key::Policy::require_existing);
        check(key.failure.ok() && key.key);
        b::DialogueOwner owner(directory, std::move(*key.key), roster, 4);
        auto blocked = take<b::DialogueFault>(consumer.finish(&owner, owner.start()));
        auto* evidence = std::get_if<b::MemoryArchiveReconcileJoin>(&blocked.evidence);
        check(blocked.code == b::DialogueCode::storage && evidence && evidence->archive &&
              evidence->archive->stage != archive::ReconcileStage::complete &&
              owner.close().closed);
        check(archive::inventory(directory).names.size() == 1);
    }
    std::error_code ec;
    check(std::filesystem::remove(calendar, ec) && !ec);
    {
        auto key = p::runtime_key::resolve(directory, p::runtime_key::Policy::require_existing);
        check(key.failure.ok() && key.key);
        b::DialogueOwner owner(directory, std::move(*key.key), roster, 4);
        auto started = take<b::DialogueStarted>(consumer.finish(&owner, owner.start()));
        check(started.restored && started.sequence == base + 2 && started.reconciliation &&
              started.reconciliation->archive &&
              started.reconciliation->archive->stage == archive::ReconcileStage::complete &&
              started.reconciliation->archive->joined.size() == 1);
        check(archive::inventory(directory).names.empty());
        auto route = configure(owner);
        check(bool(route.binding));
        auto request = input(owner, 1, "second", "second question", false);
        request.policy.endpoint = route.binding->endpoint;
        request.policy.digest = route.binding->digest;
        successful(take<b::DialogueTurn>(consumer.finish(&owner, owner.begin(std::move(request)))),
                   base + 3, "private second answer");
        check(owner.close().closed);
    }
    verify_modules(base + 3);
    auto days = std::filesystem::directory_iterator(calendar, ec);
    check(!ec);
    std::set<std::string> message_ids;
    std::size_t rows = 0;
    for (auto const& entry : days)
        if (entry.path().extension() == ".jsonl") {
            std::ifstream stream(entry.path());
            std::string row;
            while (std::getline(stream, row)) {
                auto row_value = take<ir::Json>(ir::parse_json(row));
                if (row_value["type"] == "message") {
                    check(message_ids.insert(row_value["message_id"].get<std::string>()).second);
                    ++rows;
                } else
                    check(row_value["type"] == "header");
            }
            check(stream.eof());
        }
    check(rows == 2);
}
void composed_human_host(std::string root, std::string manifest) {
    class Joiner final : public b::DialogueJoiner {
        Consumer consumer_;

      public:
        b::HumanDialogueHost* host = nullptr;
        bool tested = false, probe_configuration = false, configuration_tested = false;
        int wait_identity(int fd) override {
            return wait_identity_fixture(fd);
        }
        std::optional<b::DialogueStep> finish(b::DialogueOwner* owner,
                                              b::DialogueStep step) override {
            if (host && probe_configuration && !configuration_tested &&
                std::holds_alternative<b::DialogueWait>(step)) {
                configuration_tested = true;
                auto refused = host->close();
                check(!refused.controls_closed && !refused.dialogue.closed &&
                      refused.configuration_directory &&
                      refused.configuration_directory->stage ==
                          b::configuration::Stage::retirement);
                // A refused close has not withdrawn any of the other domains.
                auto observed = take<pal::native_v1::control::RegistryStatus>(
                    host->configuration(b::ConfigurationQuery::control_inspect, this));
                check(observed.code == pal::native_v1::execution::GateCode::ok);
            } else if (host && !probe_configuration &&
                       std::holds_alternative<b::DialogueWait>(step) && !tested) {
                tested = true;
                auto rejected = host->close();
                check(!rejected.controls_closed && !rejected.dialogue.closed);
                auto recursive = host->consume(this, {{2, 99}, "not a second input"});
                check(recursive.route == b::HumanReplyRoute{2, 99});
                check(take<b::HumanFailed>(std::move(recursive.reply)).stage ==
                      b::HumanError::not_ready);
            }
            return consumer_.finish(owner, std::move(step));
        }
    } joiner;
    auto malformed = take<b::HumanStartupFailure>(
        b::HumanDialogueHost::open(root, manifest + ".missing", &joiner));
    check(malformed.stage == b::HumanStartupStage::deployment &&
          malformed.cleanup.controls_closed && malformed.cleanup.dialogue.closed);
    // A late failure after physical restore and settings configuration must
    // also withdraw the prepared graph and release the same root lock.
    auto bad_manifest = manifest + ".invalid";
    {
        std::ifstream source(manifest);
        std::string bytes((std::istreambuf_iterator<char>(source)), {});
        auto parsed = ir::parse_json(bytes);
        auto* spec = std::get_if<ir::Json>(&parsed);
        check(spec && (*spec)["shapes"].is_array());
        (*spec)["shapes"][0]["path"] = root + "/missing-image.so";
        std::ofstream output(bad_manifest);
        output << spec->dump();
        check(output.good());
    }
    auto late_failure =
        take<b::HumanStartupFailure>(b::HumanDialogueHost::open(root, bad_manifest, &joiner));
    check(late_failure.stage == b::HumanStartupStage::catalogue &&
          late_failure.cleanup.controls_closed && late_failure.cleanup.dialogue.closed &&
          std::holds_alternative<m::HostPersistedCatalogueReceipt>(late_failure.evidence));
    auto first = take<b::HumanHostReady>(b::HumanDialogueHost::open(root, manifest, &joiner));
    check(!first.restored.restored && first.restored.sequence == 0 &&
          first.selection.setting.view &&
          first.selection.setting.view->active == "fixture-offline");
    auto status = take<pal::native_v1::control::RegistryStatus>(
        first.host->configuration(b::ConfigurationQuery::control_inspect, &joiner));
    check(status.code == pal::native_v1::execution::GateCode::ok && status.generation == 1 &&
          status.alias_count == 2 &&
          status.commands ==
              std::vector<std::string>({"btw", "cache_policy", "compact", "confirm", "control",
                                        "interrupt", "log", "model", "quit", "refresh_llm_endpoint",
                                        "reset", "status", "think"}));
    joiner.host = first.host.get();
    joiner.probe_configuration = true;
    auto observation =
        take<m::HostCacheConfigurationObservation>(first.host->cache_configuration({}, &joiner));
    auto cache = std::move(observation.configuration);
    check(observation.reminder && observation.reminder->code == m::HostCatalogCode::ok &&
          !observation.reminder->observation.present);
    check(observation.deadline && std::get<m::reminder::DeadlineRefusal>(*observation.deadline) ==
                                      m::reminder::DeadlineRefusal::absent);
    joiner.probe_configuration = false;
    check(joiner.configuration_tested);
    check(cache.storage && cache.storage.extent == m::settings::Extent::not_applied &&
          cache.current && cache.current->enabled && cache.current->lead_seconds == "300");
    joiner.host = nullptr;
    auto locked = take<b::HumanStartupFailure>(b::HumanDialogueHost::open(root, manifest, &joiner));
    check(locked.stage == b::HumanStartupStage::root_lock && locked.cleanup.controls_closed &&
          locked.cleanup.dialogue.closed);
    std::thread foreign([&] {
        check(std::holds_alternative<b::ConfigurationUnavailable>(
            first.host->configuration(b::ConfigurationQuery::control_inspect, &joiner)));
        check(std::holds_alternative<b::ConfigurationUnavailable>(
            first.host->cache_configuration({}, &joiner)));
        auto rejected = first.host->close();
        check(!rejected.controls_closed && !rejected.dialogue.closed && rejected.dialogue.failure &&
              rejected.dialogue.failure->code == b::DialogueCode::wrong_owner);
        auto delivery = first.host->consume(&joiner, {{4, 1}, "foreign input"});
        check(delivery.route == b::HumanReplyRoute{4, 1});
        check(take<b::HumanFailed>(std::move(delivery.reply)).stage == b::HumanError::not_ready);
    });
    foreign.join();
    joiner.host = first.host.get();
    auto submit = [&](b::HumanReplyRoute route, std::string text) {
        auto delivery = first.host->consume(&joiner, {route, std::move(text)});
        check(delivery.route == route);
        return std::move(delivery.reply);
    };
    check(take<b::HumanFailed>(submit({0, 1}, "invalid scope")).stage ==
          b::HumanError::invalid_input);
    check(take<b::HumanFailed>(submit({1, 0}, "invalid request")).stage ==
          b::HumanError::invalid_input);
    successful(take<b::DialogueTurn>(submit({1, 1}, "first question")), 1, "private first answer");
    check(joiner.tested);
    auto offer = take<b::HumanResetOffered>(submit({1, 2}, "/reset"));
    auto confirm = "/reset confirm " + offer.request_id;
    check(take<b::HumanRefused>(submit({2, 1}, confirm)).reason ==
          b::HumanRefusal::no_confirmation);
    check(take<b::HumanRefused>(submit({1, 3}, confirm)).reason ==
          b::HumanRefusal::no_confirmation);
    auto fresh = take<b::HumanResetOffered>(submit({1, 4}, "/reset"));
    check(fresh.request_id != offer.request_id);
    auto closed = first.host->close();
    check(closed.controls_closed && closed.dialogue.closed && first.host->close().dialogue.closed);
    check(std::holds_alternative<b::ConfigurationUnavailable>(
        first.host->configuration(b::ConfigurationQuery::control_inspect, &joiner)));
    check(take<b::HumanFailed>(submit({1, 5}, "no further input")).stage ==
          b::HumanError::not_ready);
    joiner.host = nullptr;
    auto second = take<b::HumanHostReady>(b::HumanDialogueHost::open(root, manifest, &joiner));
    check(second.restored.restored && second.restored.sequence == 1);
    auto delivery = second.host->consume(&joiner, {{3, 1}, "second question"});
    check(delivery.route == b::HumanReplyRoute{3, 1});
    successful(take<b::DialogueTurn>(std::move(delivery.reply)), 2, "private second answer");
    auto done = second.host->close();
    check(done.controls_closed && done.dialogue.closed);
}
// A detached closed history exchange is data only. Reject orphaned,
// mismatched or unresolved result sequences before provider preparation.
void inline_history_compact_source() {
    using m::compact::Admission;
    using m::compact::Action;
    Admission standard({4096}, {3500}, {2000}, false, false);
    check(standard.resident_source({2000}, {1800}).action == Action::describe);
    Admission limited({4096}, {3500}, {2000}, false, false);
    check(limited.resident_source({2001}, {1800}).action == Action::refused);
    check(limited.failed(false) == m::compact::FailureDisposition::ordinary);
    Admission authorized({4096}, {3500}, {0}, false, false);
    check(authorized.resident_source({2001}, {1800}).action == Action::describe);
    Admission physical({4096}, {3500}, {0}, false, false);
    check(physical.resident_source({3501}, {1800}).action == Action::refused);
    auto frozen = [](std::vector<ir::Message> messages) {
        auto count = messages.size();
        auto batch = take<ir::MessageBatch>(ir::NativeValues::seal_messages(std::move(messages)));
        auto range = take<ir::MessageSlice>(ir::MessageSlice::select(std::move(batch), 0, count));
        return take<ir::FrozenInput>(ir::NativeValues::seal_input({std::move(range)}));
    };
    auto call = [](std::string id, std::string message) {
        return ir::Message{ir::Role::assistant,
                           {ir::ToolCall{std::move(id), "read_checklist"}},
                           std::move(message)};
    };
    auto result = [](std::string id, std::string message, std::string name = "read_checklist") {
        return ir::Message{
            ir::Role::tool,
            {ir::ToolResult{std::move(id), std::move(name), "inert historical note"}},
            std::move(message)};
    };
    auto admitted = [](ir::FrozenInput input) {
        return m::replay::compact_source_issue(input).empty();
    };
    auto good = frozen({call("a", "a-call"), result("a", "a-result")});
    check(admitted(good));
    ir::Message jpeg{
        ir::Role::user, {ir::Image{"data:image/jpeg;base64,/9j/2Q==", "image/jpeg"}}, "jpeg"};
    std::vector<ir::Message> history;
    for (int i = 0; i < 40; ++i) {
        auto index = std::to_string(i);
        if (i == 8)
            history.push_back(jpeg);
        else
            history.push_back({ir::Role::user, {ir::Text{"next"}}, "user-" + index});
        for (int j = 0; j < 10 + (i % 2); ++j) {
            auto id = index + "-" + std::to_string(j);
            history.push_back(call(id, "call-" + id));
            history.push_back(result(id, "result-" + id));
        }
    }
    check(admitted(frozen(std::move(history))));
    auto fixed = take<ir::MessageBatch>(
        ir::NativeValues::seal_messages({{ir::Role::system, {ir::Text{"fixed"}}, "system"}}));
    ir::Message removed{ir::Role::developer, {ir::Text{"withdrawn"}}, "withdrawn"};
    auto batch = take<ir::MessageBatch>(ir::NativeValues::seal_messages({removed, jpeg}));
    h::FrozenSpanProof proof;
    ir::Json metadata = {{"prompt_context_state", {{"excluded", {"withdrawn"}}}}};
    proof.turns.push_back({"history",
                           {h::MessageSeries(batch), 0, 2},
                           h::FrozenTurnHeader{h::TurnState::settled, 1, metadata}});
    h::FrozenSpanPin pin{flux_foundry::make_lite_ptr<const h::FrozenSpanProof>(std::move(proof)),
                         pal::native_v1::ThreadAffinity{}, "fixture"};
    auto visible = h::project_owned_frozen_compact(pin, fixed, true, m::replay::window_schema);
    check(visible.outcome && visible.ids == std::vector<std::string>{"system", "jpeg"});
    check(pin.value->turns.front().messages.size() == 2);
    auto successor_image = frozen({jpeg});
    m::replay::HistoryAdmission modality{};
    check(!m::replay::ordinary_successor_layout(successor_image, modality));
    modality.vision = true;
    check(m::replay::ordinary_successor_layout(successor_image, modality) == 0);
    jpeg.role = ir::Role::assistant;
    check(!m::replay::ordinary_successor_layout(frozen({jpeg}), modality));
    check(!admitted(frozen({jpeg})));
    check(!admitted(frozen({result("a", "a-result")})));
    check(!admitted(frozen({call("a", "a-call")})));
    check(!admitted(frozen({call("a", "a-call"), result("b", "b-result")})));
    check(!admitted(frozen({call("a", "a-call"), result("a", "a-result", "different")})));
    check(!admitted(frozen({call("a", "a-call"), call("b", "b-call"), result("a", "a-result"),
                            result("b", "b-result")})));
    ir::Message combined{ir::Role::assistant,
                         {ir::ToolCall{"a", "read_checklist"}, ir::ToolCall{"b", "read_checklist"}},
                         "call"};
    check(admitted(frozen({combined, result("a", "a-result"), result("b", "b-result")})));
    check(!admitted(frozen({combined, result("a", "a-result"), result("a", "repeated-result")})));
    auto historical = result("a", "snapshot-result");
    std::get<ir::ToolResult>(historical.parts[0])
        .snapshot_refs.push_back({std::string(32, 'a'), "/private-fixture-never-opened",
                                  std::string(64, 'b'), 23, "a", "unknown"});
    auto local = frozen({call("a", "a-call"), std::move(historical)});
    check(admitted(local));
    auto external = result("a", "a-result");
    std::get<ir::ToolResult>(external.parts[0]).replay_result_ref = "opaque-reference";
    check(m::replay::compact_source_issue(frozen({call("a", "a-call"), std::move(external)})) ==
          "compact tool result needs external replay material");
}

struct SnapshotAckFaultSync {
    inline static bool fail = false;
    static int sync(int dir) noexcept {
        if (std::exchange(fail, false)) {
            errno = EIO;
            return -1;
        }
        return ::fsync(dir);
    }
};

void passive_snapshot_custody() {
    std::error_code error;
    auto directory =
        (std::filesystem::temp_directory_path(error) / "pal-snapshot-custody-XXXXXX").string();
    check(!error && ::mkdtemp(directory.data()) != nullptr);
    directory = std::filesystem::canonical(directory, error).string();
    check(!error);
    auto root = directory + "/data/result-snapshots";
    check(std::filesystem::create_directories(root, error) && !error);
    {
        auto roster = passive_descriptors().descriptors.current;
        roster.push_back({"execution", "2", {"2"}, 200});
        auto plan = take<std::unique_ptr<b::PassiveCheckpointPlan>>(
            b::PassiveCheckpointPlan::bind(std::move(roster), root));
        auto fresh = take<std::unique_ptr<b::PassiveCheckpointModules>>(plan->restore({}, false));
        auto parts = take<b::PassiveContributions>(fresh->capture());
        p::Json modules = p::Json::object();
        for (auto& part : parts) {
            auto payload = p::decode_value(std::move(part.payload.bytes));
            check(payload.failure.ok());
            modules.emplace(part.module_id, p::Json{{"schema_version", part.schema_version},
                                                    {"payload", std::move(payload.value)}});
        }
        auto reference = [&](char id) {
            return ir::SnapshotRef{
                std::string(32, id),     root + "/" + std::string(32, id) + ".txt",
                std::string(64, id),     23,
                "private-closed-result", "unknown"};
        };
        auto first = reference('a'), second = reference('b');
        {
            auto active =
                take<std::unique_ptr<b::PassiveCheckpointModules>>(plan->restore({}, false));
            check(!plan->bind_turn_captures(&*active, 123, {"active", 10, {first}}));
            check(!plan->bind_turn_captures(&*active, 123, {"active", 10, {first}}));
            check(plan->bind_turn_captures(&*active, 123, {"active", 10, {first, second}})
                      .has_value());
            check(!plan->bind_turn_captures(&*active, 123, {"active", 11, {first, second}}));
            check(plan->bind_turn_captures(&*active, 123, {"active", 9, {first, second}})
                      .has_value());
            check(plan->bind_turn_captures(&*active, 123, {"active", 12, {second}}).has_value());
            check(plan->bind_turn_captures(&*active, 123, {"other", 12, {first}}).has_value());
            check(plan->bind_turn_captures(&*active, 124, {"active", 12, {first, second}})
                      .has_value());
            auto changed = second;
            changed.digest = std::string(64, 'f');
            check(plan->bind_turn_captures(&*active, 123, {"active", 12, {first, changed}})
                      .has_value());
            auto after = take<b::PassiveCheckpointCapture>(active->capture_checkpoint());
            auto expected = ir::Json::array(
                {ir::Json(b::snapshot_row(&first)), ir::Json(b::snapshot_row(&second))});
            auto active_keys = std::vector<h::TurnKey>{{"active", 11}};
            check(after.snapshots &&
                  after.snapshots->matches(&expected, &after.values, 123, &active_keys));
        }
        modules["execution"]["payload"]["result_snapshots"]["refs"].push_back(
            b::snapshot_row(&first));
        auto restore = [&](std::vector<ir::SnapshotRef> original,
                           std::vector<b::SnapshotHistoryRecord> history) {
            auto packed = p::encode_value({{"modules", modules}});
            check(packed.failure.ok());
            return plan->restore(std::move(packed.value), true, std::move(original),
                                 std::move(history), 123);
        };
        auto candidate = take<std::unique_ptr<b::PassiveCheckpointModules>>(
            restore({first, second}, {{"turn-one", 1, {first}}, {"turn-two", 2, {second}}}));
        check(candidate->has_snapshot_records());
        auto captured = take<b::PassiveCheckpointCapture>(candidate->capture_checkpoint());
        check(captured.snapshots.has_value());
        auto refs = ir::Json::array(
            {ir::Json(b::snapshot_row(&first)), ir::Json(b::snapshot_row(&second))});
        std::vector<h::TurnKey> keys{{"turn-one", 1}, {"turn-two", 2}};
        check(captured.snapshots->matches(&refs, &captured.values, 123, &keys));
        auto duplicate = refs;
        duplicate.push_back(refs[0]);
        duplicate.back()["coverage"] = "another historical description";
        check(captured.snapshots->matches(&duplicate, &captured.values, 123, &keys));
        duplicate.back()["digest"] = std::string(64, 'c');
        check(!captured.snapshots->matches(&duplicate, &captured.values, 123, &keys));
        auto wrong_keys = keys;
        ++wrong_keys[1].token;
        check(!captured.snapshots->matches(&refs, &captured.values, 123, &wrong_keys));
        check(!captured.snapshots->matches(&refs, &captured.values, 124, &keys));
        auto missing = refs;
        missing.erase(missing.begin());
        check(!captured.snapshots->matches(&missing, &captured.values, 123, &keys));
        auto wrong = refs;
        wrong[0]["digest"] = std::string(64, 'c');
        check(!captured.snapshots->matches(&wrong, &captured.values, 123, &keys));
        wrong = refs;
        wrong[0]["coverage"] = "different";
        check(captured.snapshots->matches(&wrong, &captured.values, 123, &keys));
        auto changed = captured.values;
        changed[1].payload.bytes.clear();
        check(!captured.snapshots->matches(&refs, &changed, 123, &keys));
        auto packed = p::decode_value(captured.values[1].payload.bytes);
        check(packed.failure.ok() &&
              packed.value["result_snapshots"]["refs"] ==
                  p::Json::array({b::snapshot_row(&first), b::snapshot_row(&second)}));
        check(!candidate->record_user("next-private-turn"));
        auto advanced = take<b::PassiveCheckpointCapture>(candidate->capture_checkpoint());
        check(advanced.snapshots &&
              advanced.snapshots->matches(&refs, &advanced.values, 123, &keys));
        check(!captured.snapshots->matches(&refs, &advanced.values, 123, &keys));
        // A reset transfers only exact history-owned references into debt.
        // All unrelated unbound references remain conserved in the successor.
        auto unrelated = reference('c');
        modules["execution"]["payload"]["result_snapshots"]["refs"].push_back(
            b::snapshot_row(&unrelated));
        auto reset_source = take<std::unique_ptr<b::PassiveCheckpointModules>>(
            restore({first, second}, {{"turn-one", 1, {first}}, {"turn-two", 2, {second}}}));
        check(!reset_source->record_user("old-turn"));
        auto live_before = take<b::PassiveContributions>(reset_source->capture());
        h::LogicalResultCut compact_cut{123, 17, 1, {"old-result"}, {"old-result"}};
        b::SnapshotCompactCut physical_cut{
            1,
            {123,
             {{"turn-one", 1}, {"turn-two", 2}},
             {{first.snapshot_id, first}, {second.snapshot_id, second}}},
            {123, {{"turn-two", 2}}, {{second.snapshot_id, second}}}};
        auto physical = take<b::PassiveRetirementCandidate>(
            plan->prepare_snapshot_compact(&*reset_source, compact_cut, physical_cut));
        check(physical.snapshots && physical.snapshots->matches(&physical_cut) &&
              physical.snapshots->matches_contributions(&physical.contributions));
        auto bad_cut = physical_cut;
        ++bad_cut.after.turns["turn-two"];
        check(!physical.snapshots->matches(&bad_cut));
        check(take<b::PassiveModuleFault>(
                  plan->prepare_snapshot_compact(&*reset_source, compact_cut, bad_cut))
                  .stage == b::PassiveStage::prepare);
        check(!physical.snapshots->matches_contributions(&changed));
        check(physical.modules->pending_snapshot_retirements() == 1 &&
              reset_source->pending_snapshot_retirements() == 0);
        auto survivor = physical.snapshots->retained();
        auto second_rows = ir::Json::array({b::snapshot_row(&second)});
        auto second_keys = std::vector<h::TurnKey>{{"turn-two", 2}};
        check(survivor &&
              survivor->matches(&second_rows, &physical.contributions, 123, &second_keys));
        auto physical_state = p::decode_value(physical.contributions[1].payload.bytes);
        check(physical_state.failure.ok() &&
              physical_state.value["result_snapshots"]["refs"].size() == 3 &&
              physical_state.value["result_snapshots"]["pending_retirements"] ==
                  p::Json::array({first.snapshot_id}));
        check(physical.matches_source(&live_before));
        auto shared_source = take<std::unique_ptr<b::PassiveCheckpointModules>>(
            restore({first, second}, {{"turn-one", 1, {first}}, {"turn-two", 2, {first, second}}}));
        auto shared_cut = physical_cut;
        shared_cut.after.references.emplace(first.snapshot_id, first);
        auto shared = take<b::PassiveRetirementCandidate>(
            plan->prepare_snapshot_compact(&*shared_source, compact_cut, shared_cut));
        check(shared.modules->pending_snapshot_retirements() == 0 &&
              shared.snapshots->matches(&shared_cut));
        h::LogicalResultCut cut{123, 17, {}, {"old-result"}, {"old-result"}};
        auto reset = take<b::PassiveSnapshotResetCandidate>(
            plan->prepare_snapshot_reset(&*reset_source, cut));
        check(reset.logical.matches(&cut) &&
              reset.logical.matches_contributions(&reset.contributions));
        check(reset.snapshots.pending() == 2 &&
              reset.snapshots.matches(&refs, &reset.contributions, 123, &keys));
        check(!reset.snapshots.matches(&missing, &reset.contributions, 123, &keys));
        check(!reset.snapshots.matches(&refs, &reset.contributions, 124, &keys));
        check(!reset.snapshots.matches(&refs, &changed, 123, &keys));
        check(reset.modules->pending_snapshot_retirements() == 2);
        auto next = p::decode_value(reset.contributions[1].payload.bytes);
        check(next.failure.ok() && next.value["logical_execution"]["sessions"].empty() &&
              next.value["turn_contexts"].empty());
        auto& saved_refs = next.value["result_snapshots"];
        check(saved_refs["refs"].size() == 3 &&
              saved_refs["pending_retirements"] ==
                  p::Json::array({first.snapshot_id, second.snapshot_id}));
        check(std::ranges::find(saved_refs["refs"], b::snapshot_row(&unrelated)) !=
              saved_refs["refs"].end());
        auto unchanged = take<b::PassiveContributions>(reset_source->capture());
        check(unchanged[1].payload.bytes == live_before[1].payload.bytes);
        auto previous = modules["execution"]["payload"];
        modules["execution"]["payload"] = next.value;
        auto debt = take<std::unique_ptr<b::PassiveCheckpointModules>>(restore({}, {}));
        check(debt->pending_snapshot_retirements() == 2);
        auto prepared_cleanup =
            take<b::PassiveSnapshotCleanupCandidate>(plan->prepare_snapshot_cleanup(&*debt));
        check(prepared_cleanup.plan.count() == 2 &&
              prepared_cleanup.modules->pending_snapshot_retirements() == 0);
        auto command = std::move(prepared_cleanup.plan).consume();
        check(command.retired.size() == 2 && command.retired[0].snapshot_id == first.snapshot_id &&
              command.retired[1].snapshot_id == second.snapshot_id);
        auto predecessor = p::decode_value(command.source);
        auto successor = p::decode_value(command.successor);
        check(predecessor.failure.ok() && predecessor.value == next.value &&
              successor.failure.ok());
        check(successor.value["result_snapshots"] ==
              p::Json{{"refs", p::Json::array({b::snapshot_row(&unrelated)})}});
        check(debt->pending_snapshot_retirements() == 2);
        check(
            take<b::PassiveModuleFault>(plan->prepare_snapshot_cleanup(&*prepared_cleanup.modules))
                .stage == b::PassiveStage::prepare);
        // A prior debt may coexist with a current History reference after
        // restore. The detached acknowledgement must retain exact ownership.
        auto with_history = take<std::unique_ptr<b::PassiveCheckpointModules>>(
            restore({unrelated}, {{"new-turn", 4, {unrelated}}}));
        auto preserved = take<b::PassiveSnapshotCleanupCandidate>(
            plan->prepare_snapshot_cleanup(&*with_history));
        auto preserved_capture =
            take<b::PassiveCheckpointCapture>(preserved.modules->capture_checkpoint());
        auto preserved_rows = ir::Json::array({b::snapshot_row(&unrelated)});
        auto preserved_keys = std::vector<h::TurnKey>{{"new-turn", 4}};
        check(preserved_capture.snapshots &&
              preserved_capture.snapshots->matches(&preserved_rows, &preserved_capture.values, 123,
                                                   &preserved_keys));
        check(with_history->pending_snapshot_retirements() == 2);

        check(take<b::PassiveModuleFault>(restore({first}, {{"turn-one", 1, {first}}})).stage ==
              b::PassiveStage::install);
        modules["execution"]["payload"]["result_snapshots"]["pending_retirements"].push_back(
            std::string(32, 'd'));
        check(take<b::PassiveModuleFault>(restore({}, {})).stage == b::PassiveStage::prepare);
        modules["execution"]["payload"] = std::move(previous);
        ir::SnapshotRef conflicting = first;
        conflicting.digest = std::string(64, 'c');
        check(
            take<b::PassiveModuleFault>(restore({first}, {{"turn-one", 1, {conflicting}}})).stage ==
            b::PassiveStage::install);
        auto foreign = second;
        foreign.path = directory + "/unrelated.txt";
        check(take<b::PassiveModuleFault>(restore({foreign}, {})).stage ==
              b::PassiveStage::install);
        auto orphan = take<std::unique_ptr<b::PassiveCheckpointModules>>(restore({}, {}));
        auto orphan_capture = take<b::PassiveCheckpointCapture>(orphan->capture_checkpoint());
        check(orphan->has_snapshot_records() && !orphan_capture.snapshots);
        check(std::filesystem::is_empty(root, error) && !error);
        // Exact durable subtraction on a private journal: a partial physical
        // result must preserve every debt until the entire batch is confirmed.
        std::string hash = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
        first.digest = second.digest = hash;
        first.size_bytes = second.size_bytes = 3;
        next.value["result_snapshots"]["refs"] = p::Json::array(
            {b::snapshot_row(&first), b::snapshot_row(&second), b::snapshot_row(&unrelated)});
        modules["execution"]["payload"] = next.value;
        auto pending = take<std::unique_ptr<b::PassiveCheckpointModules>>(restore({}, {}));
        auto prepare = [&] {
            return take<b::PassiveSnapshotCleanupCandidate>(
                plan->prepare_snapshot_cleanup(&*pending));
        };
        p::Json durable{{"schema_version", "1"},
                        {"logical_coroutine_id", "pal:resident"},
                        {"workflow_id", "pal:resident"},
                        {"stage_key", "reset"},
                        {"producer_fencing_token", 1},
                        {"runtime_spec_hash", "private-test"},
                        {"modules", modules},
                        {"sequence", 1}};
        p::Hash key{};
        p::Journal journal(directory, p::Key(key), false);
        auto packed_durable = p::encode_value(durable);
        check(packed_durable.failure.ok());
        auto saved = journal.save({std::move(packed_durable.value)}, false);
        check(saved.failure.ok() && saved.changed && saved.sequence == 1);
        std::ofstream(first.path) << "abc";
        std::ofstream(second.path) << "bad";
        std::ofstream(unrelated.path) << "unrelated";
        auto stale = prepare();
        auto stale_receipt = journal.settle_snapshot_retirements(2, std::move(stale.plan));
        check(stale_receipt.journal.failure.code == p::Code::stale &&
              stale_receipt.confirmed == 0 && std::filesystem::exists(first.path));
        auto partial = prepare();
        auto failed = journal.settle_snapshot_retirements(1, std::move(partial.plan));
        check(!failed.journal.failure.ok() && failed.physical_failure && failed.confirmed == 1 &&
              failed.requested == 2 && !failed.journal.changed);
        check(!std::filesystem::exists(first.path) && std::filesystem::exists(second.path) &&
              std::filesystem::exists(unrelated.path));
        auto read = journal.read();
        auto still_pending = p::decode_value(std::move(read.snapshot));
        check(read.failure.ok() && read.sequence == 1 && still_pending.failure.ok() &&
              still_pending.value["modules"]["execution"]["payload"] == next.value);
        std::ofstream(second.path, std::ios::trunc) << "abc";
        auto retry = prepare();
        auto joined = journal.settle_snapshot_retirements(1, std::move(retry.plan));
        check(joined.journal.failure.ok() && joined.journal.changed &&
              joined.journal.sequence == 2 && joined.confirmed == 2 && !joined.physical_failure);
        check(!std::filesystem::exists(second.path) && std::filesystem::exists(unrelated.path) &&
              pending->pending_snapshot_retirements() == 2);
        auto restored_read = journal.read();
        auto observed = p::decode_value(std::move(restored_read.snapshot));
        auto expected = take<b::PassiveContributions>(retry.modules->capture());
        auto expected_execution = p::decode_value(expected[1].payload.bytes);
        check(restored_read.failure.ok() && restored_read.sequence == 2 && observed.failure.ok() &&
              expected_execution.failure.ok());
        durable["modules"]["execution"]["payload"] = expected_execution.value;
        durable["sequence"] = 2;
        check(observed.value == durable);
        journal.close();

        // Publication can become uncertain after all physical receipts.
        // Recreate only the synthetic debt fixture and inject head-directory
        // sync failure; no live candidate may be treated as committed.
        p::JournalOwner<SnapshotAckFaultSync> uncertain(directory, p::Key(key), false);
        check(uncertain.read().sequence == 2);
        auto debt_fixture = durable;
        debt_fixture["modules"]["execution"]["payload"] = next.value;
        debt_fixture["sequence"] = 3;
        auto repacked = p::encode_value(debt_fixture);
        check(repacked.failure.ok());
        auto republished = uncertain.save({std::move(repacked.value)}, false);
        check(republished.failure.ok() && republished.sequence == 3);
        std::ofstream(first.path) << "abc";
        std::ofstream(second.path) << "abc";
        auto unjoined = prepare();
        SnapshotAckFaultSync::fail = true;
        auto unknown = uncertain.settle_snapshot_retirements(3, std::move(unjoined.plan));
        check(unknown.confirmed == 2 && !unknown.physical_failure &&
              unknown.journal.failure.extent == p::Extent::unknown && !unknown.journal.changed &&
              !unknown.matches(3, 2, "private-test"));
        check(pending->pending_snapshot_retirements() == 2 &&
              !std::filesystem::exists(first.path) && !std::filesystem::exists(second.path));
        auto refused = prepare();
        check(uncertain.settle_snapshot_retirements(3, std::move(refused.plan))
                  .journal.failure.code == p::Code::stale);
        uncertain.close();
        // The actual authenticated head, not the uncertain receipt, decides
        // the cold successor. Here rename happened before the injected sync
        // error; the on-disk head already contains the exact ack.
        p::Journal recovered(directory, p::Key(key), false);
        auto completed = recovered.read();
        auto payload = p::decode_value(std::move(completed.snapshot));
        durable["sequence"] = 4;
        check(completed.failure.ok() && completed.sequence == 4 && payload.failure.ok() &&
              payload.value == durable);
        check(std::filesystem::exists(unrelated.path));
        recovered.close();
    }
    std::filesystem::remove_all(directory, error);
    check(!error);
}

void passive_execution_clock() {
    auto roster = passive_descriptors().descriptors.current;
    roster.push_back({"execution", "2", {"2"}, 200});
    auto plan = take<std::unique_ptr<b::PassiveCheckpointPlan>>(
        b::PassiveCheckpointPlan::bind(std::move(roster)));
    auto candidate = take<std::unique_ptr<b::PassiveCheckpointModules>>(plan->restore({}, false));
    check(!candidate->record_user("turn-one"));
    check(!candidate->record_user("turn-one"));
    check(!candidate->record_user("turn-two"));
    auto captured = take<b::PassiveContributions>(candidate->capture());
    check(captured.size() == 2 && captured[1].module_id == "execution");
    auto state = p::decode_value(captured[1].payload.bytes);
    check(state.failure.ok() &&
          state.value["logical_execution"]["sessions"]["pal:resident"]["current_user_turn"] == 2);
    check(state.value["turn_contexts"].size() == 2);
    p::Json modules = p::Json::object();
    for (auto part : captured) {
        auto decoded = p::decode_value(std::move(part.payload.bytes));
        check(decoded.failure.ok());
        modules.emplace(part.module_id, p::Json{{"schema_version", part.schema_version},
                                                {"payload", std::move(decoded.value)}});
    }
    auto restore = [&](p::Json values) {
        auto shell = p::encode_value({{"modules", std::move(values)}});
        check(shell.failure.ok());
        return plan->restore(std::move(shell.value), true);
    };
    auto corrupt = modules;
    corrupt["execution"]["payload"]["turn_contexts"]["turn-one"]["execution_lifetime_id"] =
        "missing";
    auto invalid = take<b::PassiveModuleFault>(restore(std::move(corrupt)));
    check(invalid.module == "execution" && invalid.stage == b::PassiveStage::install);
    corrupt = modules;
    corrupt["execution"]["payload"]["result_snapshots"]["refs"].push_back(p::Json::object());
    auto unsupported = take<b::PassiveModuleFault>(restore(std::move(corrupt)));
    check(unsupported.module == "execution" && unsupported.stage == b::PassiveStage::prepare);
    // Passive metadata only: the owner exposes capture and semantic ticks,
    // not the file access surfaces of the underlying logical Store.
    auto& session =
        modules["execution"]["payload"]["logical_execution"]["sessions"]["pal:resident"];
    session["snapshots"]["fixture:one"] = {
        {"file_key", "fixture:one"}, {"digest", "fixture-digest"}, {"total_lines", 8},
        {"complete", false},         {"created_user_turn", 1},     {"expires_at_user_turn", 3},
        {"source", "delivery"}};
    session["snapshots"]["fixture:two"] = {{"file_key", "fixture:two"}, {"digest", "fixture-other"},
                                           {"total_lines", 0},          {"complete", true},
                                           {"created_user_turn", 2},    {"expires_at_user_turn", 7},
                                           {"source", "mutation"}};
    session["file_results"]["fixture-result"] = {
        {"result_id", "fixture-result"},
        {"file_key", "fixture:one"},
        {"digest", "fixture-digest"},
        {"total_lines", 8},
        {"standalone_ranges", p::Json::array({p::Json::array({1, 3})})},
        {"inherited_ranges", p::Json::array({p::Json::array({4, 5})})},
        {"parent_result_ids", p::Json::array({"parent-fixture"})},
        {"empty_file", false},
        {"complete_file", false},
        {"operation", "read"},
        {"before_digest", ""},
        {"created_user_turn", 2},
        {"line_fragments", p::Json::array({p::Json::array({6, 1, 2, 4})})}};
    auto expected = modules["execution"]["payload"];
    auto bad = modules;
    bad["execution"]["payload"]["logical_execution"]["sessions"]["pal:resident"]["snapshots"]
       ["fixture:one"]["file_key"] = "different";
    check(take<b::PassiveModuleFault>(restore(std::move(bad))).stage == b::PassiveStage::prepare);
    bad = modules;
    bad["execution"]["payload"]["logical_execution"]["sessions"]["pal:resident"]["file_results"]
       ["fixture-result"]["standalone_ranges"][0][1] = -1;
    check(take<b::PassiveModuleFault>(restore(std::move(bad))).stage == b::PassiveStage::prepare);
    bad = modules;
    bad["execution"]["payload"]["logical_execution"]["sessions"]["pal:resident"]["snapshots"]
       ["fixture:one"]["source"] = "unknown";
    check(take<b::PassiveModuleFault>(restore(std::move(bad))).stage == b::PassiveStage::prepare);
    bad = modules;
    bad["execution"]["payload"]["logical_execution"]["sessions"]["pal:resident"]["retired"] = true;
    check(take<b::PassiveModuleFault>(restore(std::move(bad))).stage == b::PassiveStage::install);
    auto restored = take<std::unique_ptr<b::PassiveCheckpointModules>>(restore(modules));
    auto roundtrip = take<b::PassiveContributions>(restored->capture());
    auto decoded = p::decode_value(std::move(roundtrip[1].payload.bytes));
    check(decoded.failure.ok() && decoded.value == expected);
    check(!restored->record_user("turn-three"));
    auto again = take<b::PassiveContributions>(restored->capture());
    auto next = p::decode_value(std::move(again[1].payload.bytes));
    check(next.failure.ok() &&
          next.value["logical_execution"]["sessions"]["pal:resident"]["current_user_turn"] == 3);
    check(next.value["turn_contexts"].size() == 3);
    auto& restored_session = next.value["logical_execution"]["sessions"]["pal:resident"];
    check(restored_session["snapshots"].size() == 1 &&
          restored_session["snapshots"]["fixture:two"] == session["snapshots"]["fixture:two"]);
    check(restored_session["file_results"] == session["file_results"]);

    h::LogicalResultCut cut{123, 9, 1, {"fixture-result", "retained"}, {"fixture-result"}};
    auto retirement =
        take<b::PassiveRetirementCandidate>(plan->prepare_result_retirement(&*restored, cut));
    check(retirement.proof.matches(&cut));
    auto wrong = cut;
    ++wrong.epoch;
    check(!retirement.proof.matches(&wrong));
    check(retirement.proof.matches_contributions(&retirement.contributions));
    auto modified = retirement.contributions;
    modified[1].payload.bytes.clear();
    check(!retirement.proof.matches_contributions(&modified));
    auto live = take<b::PassiveContributions>(restored->capture());
    check(retirement.matches_source(&live));
    auto live_state = p::decode_value(live[1].payload.bytes);
    check(live_state.failure.ok() && live_state.value == next.value);
    auto candidate_state = p::decode_value(retirement.contributions[1].payload.bytes);
    check(candidate_state.failure.ok());
    auto retired_expected = next.value;
    retired_expected["logical_execution"]["sessions"]["pal:resident"]["file_results"].erase(
        "fixture-result");
    check(candidate_state.value == retired_expected);
    check(!restored->record_user("turn-four"));
    auto live_after = take<b::PassiveContributions>(restored->capture());
    check(!retirement.matches_source(&live_after));

    auto original = take<b::PassiveContributions>(candidate->capture());
    check(original[1].payload.bytes == captured[1].payload.bytes);
}
int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--resident-effects-enabled") {
#ifdef PAL_NATIVE_TEST_TEXT_EFFECTS
        return 0;
#else
        return 77;
#endif
    }
    if (argc == 2 && std::string_view(argv[1]) == "--passive-execution-clock") {
        passive_execution_clock();
        passive_snapshot_custody();
        inline_history_compact_source();
        return 0;
    }
    if (argc == 3 && (std::string_view(argv[1]) == "--seed-passive" ||
                      std::string_view(argv[1]) == "--seed-memory")) {
        auto created = p::runtime_key::resolve(argv[2], p::runtime_key::Policy::create_if_pristine);
        check(created.failure.ok() && created.key);
        private_head(argv[2], false, std::string_view(argv[1]) == "--seed-passive");
        return 0;
    }
    if (argc == 4 && (std::string_view(argv[1]) == "--verify-passive" ||
                      std::string_view(argv[1]) == "--verify-empty-passive")) {
        std::uint64_t sequence = 0;
        auto text = std::string_view(argv[3]);
        auto parsed = std::from_chars(text.data(), text.data() + text.size(), sequence);
        check(parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size() && sequence);
        verify_passive(argv[2], sequence, std::string_view(argv[1]) == "--verify-empty-passive");
        return 0;
    }
    if (argc == 6 && std::string_view(argv[1]) == "--paid-compact") {
        paid_compact_dialogue(argv[2], argv[3], argv[4], argv[5]);
        return 0;
    }
    if (argc == 4 && std::string_view(argv[1]) == "human-host") {
        composed_human_host(argv[2], argv[3]);
        std::cout << "native dialogue host passed\n";
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--passive-module-restore") {
        auto roster = passive_descriptors().descriptors.current;
        auto invalid = roster;
        invalid.push_back(roster.back());
        auto duplicate =
            take<b::PassiveModuleFault>(b::PassiveCheckpointPlan::bind(std::move(invalid)));
        check(duplicate.stage == b::PassiveStage::bind &&
              std::get<p::manifest::Code>(duplicate.evidence) ==
                  p::manifest::Code::duplicate_module);
        invalid = roster;
        invalid.back().schema = "999";
        auto schema =
            take<b::PassiveModuleFault>(b::PassiveCheckpointPlan::bind(std::move(invalid)));
        check(schema.stage == b::PassiveStage::bind &&
              std::get<p::manifest::Code>(schema.evidence) ==
                  p::manifest::Code::unsupported_schema);
        auto plan = take<std::unique_ptr<b::PassiveCheckpointPlan>>(
            b::PassiveCheckpointPlan::bind(std::move(roster)));
        auto candidate =
            take<std::unique_ptr<b::PassiveCheckpointModules>>(plan->restore({}, false));
        auto captured = take<b::PassiveContributions>(candidate->capture());
        check(captured.size() == 1 && captured.front().module_id == "checklist" &&
              captured.front().schema_version == "1");
        auto state = p::decode_value(std::move(captured.front().payload.bytes));
        check(state.failure.ok() && state.value == p::Json{{"plan", nullptr}});
        std::thread foreign([&] {
            auto refuse = take<b::PassiveModuleFault>(candidate->capture());
            check(refuse.stage == b::PassiveStage::transaction &&
                  std::get<p::snapshot_transaction::Code>(refuse.evidence) ==
                      p::snapshot_transaction::Code::wrong_owner);
        });
        foreign.join();
        std::error_code ec;
        auto directory =
            (std::filesystem::temp_directory_path(ec) / "pal-native-passive-XXXXXX").string();
        check(!ec && ::mkdtemp(directory.data()));
        Consumer consumer;
        auto created =
            p::runtime_key::resolve(directory, p::runtime_key::Policy::create_if_pristine);
        check(created.failure.ok() && created.key);
        auto key = [&] {
            auto resolved =
                p::runtime_key::resolve(directory, p::runtime_key::Policy::require_existing);
            check(resolved.failure.ok() && resolved.key);
            return std::move(*resolved.key);
        };
        {
            auto roster = passive_descriptors();
            roster.descriptors.current.push_back({"unbound", "1", {"1"}, 200});
            b::DialogueOwner owner(directory, key(), std::move(roster), 4);
            auto failed = take<b::DialogueFault>(owner.start());
            auto evidence = std::get<b::PassiveModuleFault>(failed.evidence);
            check(failed.code == b::DialogueCode::module_state && evidence.module == "unbound" &&
                  evidence.stage == b::PassiveStage::bind &&
                  std::get<p::manifest::Code>(evidence.evidence) == p::manifest::Code::module_set &&
                  owner.close().closed);
        }
        {
            b::DialogueOwner owner(directory, key(), passive_descriptors(), 4);
            auto started = take<b::DialogueStarted>(consumer.finish(&owner, owner.start()));
            check(!started.restored && started.sequence == 0);
            auto offer = take<b::DialogueResetOffer>(owner.offer_reset());
            check(offer.sequence == 0 &&
                  take<b::DialogueResetOffer>(owner.offer_reset()).ticket == offer.ticket);
            auto foreign = offer.ticket;
            ++foreign.sequence;
            check(take<b::DialogueFault>(owner.reset({foreign, "reset-foreign", "UTC"})).code ==
                  b::DialogueCode::advice_required);
            check(!owner.cancel_reset_offer());
            check(take<b::DialogueFault>(owner.reset({offer.ticket, "reset-cancelled", "UTC"}))
                      .code == b::DialogueCode::advice_required);
            offer = take<b::DialogueResetOffer>(owner.offer_reset());
            check(!offer.clear_personal);
            check(take<b::DialogueFault>(owner.reset({offer.ticket, "reset-escalate", "UTC", true}))
                      .code == b::DialogueCode::advice_required);
            auto all_offer = take<b::DialogueResetOffer>(owner.offer_reset(true));
            check(all_offer.clear_personal && all_offer.ticket != offer.ticket);
            check(take<b::DialogueFault>(
                      owner.reset({all_offer.ticket, "reset-downgrade", "UTC", false}))
                      .code == b::DialogueCode::advice_required);
            auto reset_all = take<b::DialogueResetReport>(
                owner.reset({all_offer.ticket, "reset-empty-all", "UTC", true}));
            check(reset_all.ready && reset_all.already_empty && !reset_all.published &&
                  reset_all.checkpoint == 0 && !reset_all.storage && reset_all.personal_cleared);
            offer = take<b::DialogueResetOffer>(owner.offer_reset());
            auto reset =
                take<b::DialogueResetReport>(owner.reset({offer.ticket, "reset-empty", "UTC"}));
            check(reset.ready && reset.already_empty && !reset.published && reset.checkpoint == 0 &&
                  !reset.storage && !reset.personal_cleared);
            check(take<b::DialogueFault>(owner.reset({offer.ticket, "reset-repeat", "UTC"})).code ==
                  b::DialogueCode::advice_required);
            check(take<pr::EpochObservation>(owner.epoch()).cold() && owner.close().closed);
        }
        private_head(directory, false, true, true);
        {
            b::DialogueOwner owner(directory, key(), passive_descriptors(), 4);
            auto failed = take<b::DialogueFault>(consumer.finish(&owner, owner.start()));
            auto evidence = std::get<b::PassiveModuleFault>(failed.evidence);
            check(failed.code == b::DialogueCode::module_state && evidence.module == "checklist" &&
                  evidence.stage == b::PassiveStage::prepare &&
                  std::get<b::PassiveDomainFailure>(evidence.evidence).code ==
                      static_cast<int>(c::Code::empty_plan));
            check(take<b::DialogueFault>(owner.epoch()).code == b::DialogueCode::busy &&
                  owner.close().closed);
        }
        std::filesystem::remove_all(directory, ec);
        check(!ec);
        return 0;
    }
    bool active_fixture = argc == 2 && std::string_view(argv[1]) == "--active-restore";
    check(active_fixture || argc == 4 ||
          (argc == 5 && (std::string_view(argv[3]) == "persisted" ||
                         std::string_view(argv[3]) == "owner-compact" ||
                         std::string_view(argv[3]) == "owner-compact-modules" ||
                         std::string_view(argv[3]) == "owner-personal-epoch")));
    auto mode = active_fixture ? std::string_view("active") : std::string_view(argv[3]);
    bool stream = mode == "stream";
    bool failures = mode == "failures";
    std::error_code ec;
    auto directory =
        (std::filesystem::temp_directory_path(ec) / "pal-native-dialogue-XXXXXX").string();
    check(!ec && ::mkdtemp(directory.data()));
    Consumer consumer;
    if (mode == "persisted" || mode == "owner-compact" || mode == "owner-compact-modules" ||
        mode == "owner-personal-epoch") {
        check(argc == 5);
        if (mode == "persisted")
            persisted_dialogue(directory, argv[4], argv[1]);
        else
            owner_compact_recovery(directory, argv[4], argv[1], mode == "owner-compact-modules",
                                   mode == "owner-personal-epoch");
        std::filesystem::remove_all(directory, ec);
        check(!ec);
        std::cout << "native dialogue lifecycle passed\n";
        return 0;
    }
    if (mode == "parallel-side" || mode == "human-parallel-side") {
        if (mode == "parallel-side")
            parallel_side(directory, mount(argv[1], argv[2]));
        else
            human_parallel_side(directory, mount(argv[1], argv[2]));
        std::filesystem::remove_all(directory, ec);
        check(!ec);
        std::cout << "native concurrent side passed\n";
        return 0;
    }
    if (mode == "human-session") {
        human_session(directory, mount(argv[1], argv[2]));
        std::filesystem::remove_all(directory, ec);
        check(!ec);
        std::cout << "native dialogue lifecycle passed\n";
        return 0;
    }
    if (mode == "controls" || mode == "isolated-text") {
        controls(directory, mount(argv[1], argv[2]), mode == "isolated-text");
        std::filesystem::remove_all(directory, ec);
        check(!ec);
        std::cout << "native dialogue lifecycle passed\n";
        return 0;
    }
    if (active_fixture) {
        auto created =
            p::runtime_key::resolve(directory, p::runtime_key::Policy::create_if_pristine);
        check(created.failure.ok() && created.key);
        private_head(directory, true);
        {
            b::DialogueOwner owner(directory, std::move(*created.key), descriptors(), 4);
            auto restore = take<b::DialogueWait>(owner.start());
            auto saving = take<b::DialogueWait>(consumer.next(owner, restore));
            check(saving.ticket.operation == b::DialogueOperation::restore_save);
            auto status = take<b::DialogueStatus>(owner.status());
            check(status.activity == "starting" && owner.close_refusal());
            check(take<b::DialogueFault>(owner.epoch()).code == b::DialogueCode::busy);
            auto reconcile = take<b::DialogueWait>(consumer.next(owner, saving));
            check(reconcile.ticket.operation == b::DialogueOperation::restore_reconcile);
            auto recovered = take<b::DialogueStarted>(consumer.next(owner, reconcile));
            check(recovered.restored && recovered.sequence == 2 &&
                  recovered.interrupted_turns == 1 && recovered.reconciliation);
            check(owner.close().closed);
        }
        auto recovered = b::read_cold_restore(directory, descriptors());
        check(recovered.code == b::ColdRestoreCode::prepared && recovered.sequence == 2 &&
              recovered.memory && !recovered.memory->records->is_active("unfinished").seen);
        auto row = recovered.memory->records->read_base(
            "unfinished", recovered.memory->records->lookup("unfinished").token);
        check(bool(row.outcome));
        auto record = take<ir::Json>(ir::parse_json(row.payload));
        check(record["state"] == "interrupted" &&
              record["metadata"]["settlement_reason"] == "resident process restart");
        auto key = p::runtime_key::resolve(directory, p::runtime_key::Policy::require_existing);
        check(key.failure.ok() && key.key);
        b::DialogueOwner again(directory, std::move(*key.key), descriptors(), 4);
        auto unchanged = take<b::DialogueStarted>(consumer.finish(&again, again.start()));
        check(unchanged.sequence == 2 && unchanged.interrupted_turns == 0 &&
              unchanged.reconciliation && again.close().closed);
        std::filesystem::remove_all(directory, ec);
        check(!ec);
        return 0;
    }
#ifdef PAL_NATIVE_TEST_TEXT_EFFECTS
    if (mode == "resident-effects") {
        namespace n = pal::native_v1;
        struct Trace final : n::Observer {
            std::atomic<unsigned> releases{0};
            std::vector<std::pair<std::string, n::TraceOp>> submitted;
            unsigned accepted = 0, rejected = 0, failed = 0;
            std::vector<std::tuple<std::string, n::TraceOp, n::FaultKind, n::Extent>> faults;
            void observe(n::Trace value) noexcept override {
                std::visit(
                    [&](auto const& event) {
                        using Event = std::decay_t<decltype(event)>;
                        if constexpr (Event::mark == n::Mark::effect_submitted)
                            submitted.emplace_back(event.subject.ticket.owner.turn_id,
                                                   event.subject.op);
                        else if constexpr (Event::mark == n::Mark::local_reply_accepted)
                            ++accepted;
                        else if constexpr (Event::mark == n::Mark::effect_completed) {
                            if (auto* failed = std::get_if<n::FailureCode>(&event.status)) {
                                ++this->failed;
                                faults.emplace_back(event.subject.ticket.owner.turn_id,
                                                    event.subject.op, failed->kind, failed->extent);
                            }
                        } else if constexpr (Event::mark == n::Mark::failure) {
                            if (event.status.kind == n::FaultKind::outbox_rejected)
                                ++rejected;
                            else
                                ++failed;
                        } else if constexpr (Event::mark == n::Mark::released)
                            releases.fetch_add(1, std::memory_order_release);
                    },
                    value.observation);
            }
        } trace;
        b::DialogueTextEffects effects;
        struct Results {
            std::vector<b::DialogueTextDelivery> outbox;
            std::vector<b::DialogueTextDiagnostic> diagnostics;
            std::vector<std::uint64_t> round_sequences;
            unsigned offers = 0;
        } results;
        struct Sink final : b::DialogueTextSink {
            Results& results;
            std::string root;
            Sink(Results& value, std::string directory)
                : results(value), root(std::move(directory)) {}
            n::Reply::Result enqueue(b::DialogueTextDelivery delivery) noexcept override {
                auto observed = b::read_cold_restore(root, descriptors());
                check(observed.code == b::ColdRestoreCode::prepared && observed.memory &&
                      observed.memory->records->is_active(delivery.message).seen);
                auto messages = take<h::MessageSeries>(observed.memory->records->read_messages(
                    delivery.message, observed.memory->records->lookup(delivery.message).token));
                check(messages && !messages->empty() &&
                      messages->back()->role == ir::Role::assistant);
                // Channel ownership ends at detached text. The durable
                // History retains the full native provider replay independently.
                std::string durable_text;
                for (auto const& part : messages->back()->parts)
                    if (auto* text = std::get_if<ir::Text>(&part))
                        durable_text += text->text;
                check(durable_text == delivery.text && messages->back()->replay &&
                      messages->back()->replay->shape.value == "openai_completion" &&
                      messages->back()->replay->endpoint_id == "endpoint");
                results.round_sequences.push_back(observed.sequence);
                ++results.offers;
                if (delivery.binding == "rejected-binding")
                    return n::DeliveryRejected{"private outbox refusal"};
                auto id = "private-local-" + delivery.message;
                results.outbox.push_back(std::move(delivery));
                return n::OutboxAccepted{std::move(id)};
            }
            void diagnose(b::DialogueTextDiagnostic value) noexcept override {
                results.diagnostics.push_back(std::move(value));
            }
        };
        struct Service final : n::LoopService {
            b::DialogueTextEffects& port;
            Results& results;
            std::string root;
            m::MountInput mount;
            b::DialogueClose closure;
            Service(b::DialogueTextEffects& effect, Results& output, std::string directory,
                    m::MountInput provider)
                : port(effect), results(output), root(std::move(directory)),
                  mount(std::move(provider)) {}
            bool attach(uv_loop_s* loop) noexcept override {
                auto key =
                    p::runtime_key::resolve(root, p::runtime_key::Policy::create_if_pristine);
                check(key.failure.ok() && key.key);
                auto owner =
                    std::make_unique<b::DialogueOwner>(root, std::move(*key.key), descriptors(), 4);
                auto step = owner->start();
                while (auto* wait = std::get_if<b::DialogueWait>(&step)) {
                    check(wait_identity_fixture(wait->fd) == 0);
                    step = owner->advance(wait->ticket);
                }
                check(take<b::DialogueStarted>(std::move(step)).sequence == 0);
                auto generation = configure(*owner, std::move(mount), true);
                auto sample = input(*owner, generation, "fixture", "unused", false);
                auto cold = sample.contributions;
                auto warm = sample.contributions;
                for (auto& contribution : warm)
                    contribution.text.reset();
                return port.attach(loop, std::move(owner),
                                   {std::move(sample.policy), std::move(sample.surface),
                                    sample.limits, std::move(cold), std::move(warm),
                                    sample.timeout_ms, false},
                                   std::make_unique<Sink>(results, root));
            }
            void shutdown() noexcept override {
                closure = port.detach();
            }
        } service(effects, results, directory, mount(argv[1], argv[2]));
        auto created = n::Resident::create(
            {8, 16, 2},
            {effects.bind_effects(), trace.bind_observer(), {}, service.bind_service()});
        auto resident = take<std::unique_ptr<n::Resident>>(std::move(created));
        const std::array<std::string, 7> messages{
            "first", "second", "third", "fourth", "invalid", "invalid-body", "artifact-body"};
        const std::string image =
            "data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mP8/x8AAwMCAO+/l9sAAAAASUVORK5CYII=";
        check(resident->post(n::UserInput{
                  "ambiguous", "inline", "bound", {}, h::HumanBody{{h::HumanText{"typed"}}}}) ==
              n::Enqueue::invalid);
        for (std::size_t i = 0; i < messages.size(); ++i) {
            auto text = "private " + messages[i] + " question";
            auto binding = i == 4 ? "" : i == 1 ? "rejected-binding" : "bound-" + messages[i];
            n::UserInput opening{messages[i], std::nullopt, std::move(binding)};
            if (i == 4)
                opening.text = std::move(text); // keep the legacy failure case
            else {
                h::HumanBody body{{h::HumanText{std::move(text)}}};
                if (i == 0) {
                    body.parts.emplace_back(h::HumanInlineImage{image, "image/png"});
                    body.parts.emplace_back(h::HumanText{"native trailing segment"});
                } else if (i == 5)
                    body.parts.emplace_back(
                        h::HumanInlineImage{"not-an-inline-image", "image/png"});
                else if (i == 6)
                    body.parts.emplace_back(h::HumanArtifact{
                        "fixture-artifact", "document", "fixture.txt", "unresolved", "ready", {}});
                opening.human_body.emplace(std::move(body));
            }
            check(resident->post(std::move(opening)) == n::Enqueue::queued);
            auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            while (trace.releases.load(std::memory_order_acquire) < i + 1 &&
                   std::chrono::steady_clock::now() < deadline)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            check(trace.releases.load(std::memory_order_acquire) == i + 1);
        }
        auto drain = resident->stop_and_join();
        check(drain.clean && service.closure.closed);
        if (results.offers != 3 || results.outbox.size() != 2 ||
            results.round_sequences != std::vector<std::uint64_t>{2, 5, 10}) {
            std::cerr << "fixture offers=" << results.offers << " outbox=" << results.outbox.size()
                      << " sequences=";
            for (auto sequence : results.round_sequences)
                std::cerr << sequence << ",";
            std::cerr << "\n";
            for (auto const& diagnostic : results.diagnostics)
                std::cerr << diagnostic.diagnostic << "\n";
            for (auto const& [turn, operation, kind, extent] : trace.faults)
                std::cerr << turn << " " << int(operation) << " " << int(kind) << " " << int(extent)
                          << "\n";
        }
        check(results.offers == 3 && results.outbox.size() == 2 &&
              results.round_sequences == std::vector<std::uint64_t>{2, 5, 10});
        check(results.outbox[0].binding == "bound-first" &&
              results.outbox[1].binding == "bound-fourth" && trace.accepted == 2 &&
              trace.rejected == 1 && trace.failed == 4 && !results.diagnostics.empty());
        check(results.diagnostics.front().model_kind &&
              results.diagnostics.front().submission == m::Extent::submitted &&
              results.diagnostics.front().http_status == 429);
        check(trace.faults ==
              std::vector<std::tuple<std::string, n::TraceOp, n::FaultKind, n::Extent>>{
                  {"third", n::TraceOp::generate, n::FaultKind::transport, n::Extent::applied},
                  {"invalid", n::TraceOp::open, n::FaultKind::schema, n::Extent::not_applied},
                  {"invalid-body", n::TraceOp::open, n::FaultKind::schema, n::Extent::not_applied},
                  {"artifact-body", n::TraceOp::open, n::FaultKind::unsupported,
                   n::Extent::not_applied}});
        for (auto const& message : messages) {
            std::vector<n::TraceOp> sequence;
            for (auto const& [turn, operation] : trace.submitted)
                if (turn == message)
                    sequence.push_back(operation);
            using O = n::TraceOp;
            if (message == "invalid" || message == "invalid-body" || message == "artifact-body")
                check(sequence == std::vector<O>{O::open, O::close_turn});
            else if (message == "third")
                check(sequence ==
                      std::vector<O>{O::open, O::preflight, O::generate, O::close_turn});
            else
                check(sequence == std::vector<O>{O::open, O::preflight, O::generate, O::accept,
                                                 O::seal_round, O::reply, O::close_turn});
        }
        auto durable = b::read_cold_restore(directory, descriptors());
        check(durable.code == b::ColdRestoreCode::prepared && durable.sequence == 11 &&
              durable.memory && durable.memory->records->index().keys.size() == 4);
        for (auto const& message : messages)
            check(!durable.memory->records->is_active(message).seen);
        auto first = take<h::MessageSeries>(durable.memory->records->read_messages(
            "first", durable.memory->records->lookup("first").token));
        // Durable history receives semantic parts, not the channel binding or a
        // JSON compatibility container. Compare the reconstructed record.
        check(first && !first->empty());
        auto const& body = first->front();
        check(body->role == ir::Role::user && body->message_id == "first" &&
              body->parts.size() == 3);
        check(std::get<ir::Text>(body->parts[0]).text == "private first question");
        check(std::get<ir::Image>(body->parts[1]).source == image);
        check(std::get<ir::Text>(body->parts[2]).text == "native trailing segment");
        check(body->metadata.empty() &&
              body->owner.conversation.origin == ir::ConversationAnnotation{std::string("user")});
        std::filesystem::remove_all(directory, ec);
        check(!ec);
        std::cout << "native dialogue lifecycle passed\n";
        return 0;
    }
#endif
    if (mode == "restore-conflict") {
        auto created =
            p::runtime_key::resolve(directory, p::runtime_key::Policy::create_if_pristine);
        check(created.failure.ok() && created.key);
        private_head(directory, true);
        b::DialogueOwner owner(directory, std::move(*created.key), descriptors(), 4);
        auto restore = take<b::DialogueWait>(owner.start());
        // Ensure the owner's physical read of sequence one has completed.
        check(wait_identity_fixture(restore.fd) == 0);
        {
            auto key = p::runtime_key::resolve(directory, p::runtime_key::Policy::require_existing);
            check(key.failure.ok() && key.key);
            b::MemoryCheckpoint independent(directory, std::move(*key.key), descriptors());
            auto read = independent.begin_restore();
            check(read.code == b::MemoryCheckpointCode::ok && wait_identity_fixture(read.fd) == 0);
            auto joined = independent.take_restore(read.ticket);
            check(joined.ready && joined.transport.ok() && joined.recovery &&
                  joined.recovery->sequence == 1 && joined.recovery->memory);
            auto memory = std::move(joined.recovery->memory);
            h::CloseAction action{h::CloseKind::interrupt};
            action.reason = "independent recovery";
            auto closure =
                memory->records->prepare_record_action("unfinished", std::move(action), false);
            check(closure.outcome && closure.changed && memory->records->publish(closure.ticket));
            auto prefix = b::promote_closed_prefix(&*memory);
            check(prefix.history && prefix.cut == h::Status::ok);
            auto saving = independent.begin_save(&*memory, "restart_recovery");
            check(saving.code == b::MemoryCheckpointCode::ok &&
                  wait_identity_fixture(saving.fd) == 0);
            auto saved = independent.take_save(saving.ticket);
            check(saved.ready && saved.transport.ok() && saved.reply.failure.ok() &&
                  saved.reply.sequence == 2 && independent.close().ok());
        }
        auto recovery = take<b::DialogueWait>(consumer.next(owner, restore));
        check(recovery.ticket.operation == b::DialogueOperation::restore_save);
        auto failed = take<b::DialogueFault>(consumer.next(owner, recovery));
        check(failed.code == b::DialogueCode::storage &&
              std::get<p::Failure>(failed.evidence).code == p::Code::stale &&
              take<b::DialogueStatus>(owner.status()).activity == "faulted" &&
              owner.close().closed);
        auto durable = b::read_cold_restore(directory, descriptors());
        check(durable.code == b::ColdRestoreCode::prepared && durable.sequence == 2 &&
              durable.memory);
        auto row = durable.memory->records->read_base(
            "unfinished", durable.memory->records->lookup("unfinished").token);
        check(bool(row.outcome) &&
              take<ir::Json>(ir::parse_json(row.payload))["metadata"]["settlement_reason"] ==
                  "independent recovery");
        std::filesystem::remove_all(directory, ec);
        check(!ec);
        std::cout << "native dialogue lifecycle passed\n";
        return 0;
    }
    if (mode == "admission-crash" || mode == "round-crash") {
        // Child exits immediately after a true durable boundary, with no close
        // operation or host cleanup. A separate process owns the recovery graph.
        bool round = mode == "round-crash";
        auto child = ::fork();
        check(child >= 0);
        if (!child) {
            Consumer producer;
            auto key =
                p::runtime_key::resolve(directory, p::runtime_key::Policy::create_if_pristine);
            check(key.failure.ok() && key.key);
            b::DialogueOwner owner(directory, std::move(*key.key), descriptors(), 4);
            check(take<b::DialogueStarted>(producer.finish(&owner, owner.start())).sequence == 0);
            auto generation = configure(owner, mount(argv[1], argv[2]));
            auto opened = take<b::DialogueOpened>(
                owner.begin(input(owner, generation, "crashed", "user before restart", false)));
            auto saving = take<b::DialogueWait>(owner.checkpoint_opening(opened.ticket));
            auto admitted = take<b::DialogueOpened>(producer.next(owner, saving));
            check(admitted.point && take<b::DialogueCheckpoint>(*admitted.point).sequence == 1);
            if (round) {
                auto draft = producer.draft(owner, owner.preflight(admitted.ticket));
                auto accepted = take<b::DialogueCloseReady>(owner.accept(draft.ticket));
                auto sealed = take<b::DialogueCloseReady>(
                    producer.next(owner, take<b::DialogueWait>(owner.seal_round(accepted.ticket))));
                check(sealed.round_point &&
                      take<b::DialogueCheckpoint>(*sealed.round_point).sequence == 2);
            }
            ::_exit(0);
        }
        int status = 0;
        check(::waitpid(child, &status, 0) == child && WIFEXITED(status) &&
              WEXITSTATUS(status) == 0);
        auto old = b::read_cold_restore(directory, descriptors());
        auto old_sequence = round ? 2u : 1u;
        check(old.code == b::ColdRestoreCode::prepared && old.sequence == old_sequence &&
              old.memory && old.memory->records->is_active("crashed").seen);
        auto key = p::runtime_key::resolve(directory, p::runtime_key::Policy::require_existing);
        check(key.failure.ok() && key.key);
        b::DialogueOwner owner(directory, std::move(*key.key), descriptors(), 4);
        auto restored = take<b::DialogueStarted>(consumer.finish(&owner, owner.start()));
        check(restored.restored && restored.sequence == old_sequence + 1 &&
              restored.interrupted_turns == 1 && restored.reconciliation);
        auto durable = b::read_cold_restore(directory, descriptors());
        check(durable.code == b::ColdRestoreCode::prepared &&
              durable.sequence == restored.sequence && durable.memory &&
              !durable.memory->records->is_active("crashed").seen);
        auto before = take<h::MessageSeries>(old.memory->records->read_messages(
            "crashed", old.memory->records->lookup("crashed").token));
        auto after = take<h::MessageSeries>(durable.memory->records->read_messages(
            "crashed", durable.memory->records->lookup("crashed").token));
        check(before && after && before->size() == after->size());
        for (std::size_t i = 0; i < before->size(); ++i) {
            auto prior = ir::encode_message((*before)[i]);
            auto recovered = ir::encode_message((*after)[i]);
            check(take<ir::Json>(std::move(prior)) == take<ir::Json>(std::move(recovered)));
        }
        auto generation = configure(owner, mount(argv[1], argv[2]));
        successful(take<b::DialogueTurn>(
                       consumer.finish(&owner, owner.begin(input(owner, generation, "resumed",
                                                                 "user after restart", false)))),
                   old_sequence + 2, round ? "private second answer" : "private first answer");
        check(owner.close().closed);
        std::filesystem::remove_all(directory, ec);
        check(!ec);
        std::cout << "native dialogue lifecycle passed\n";
        return 0;
    }
    if (mode == "opening-checkpoint" || mode == "opening-conflict" || mode == "opening-continue") {
        auto key = p::runtime_key::resolve(directory, p::runtime_key::Policy::create_if_pristine);
        check(key.failure.ok() && key.key);
        b::DialogueOwner owner(directory, std::move(*key.key), descriptors(), 4);
        check(take<b::DialogueStarted>(consumer.finish(&owner, owner.start())).sequence == 0);
        auto generation = configure(owner, mount(argv[1], argv[2]));
        bool conflict = mode == "opening-conflict";
        bool proceed = mode == "opening-continue";
        if (conflict)
            private_head(directory, false);
        auto opened = take<b::DialogueOpened>(
            owner.begin(input(owner, generation, "admitted", "private admission", false)));
        check(!opened.point);
        auto bad = opened.ticket;
        ++bad.session;
        check(take<b::DialogueFault>(owner.checkpoint_opening(bad)).code == b::DialogueCode::stale);
        std::thread other([&] {
            check(take<b::DialogueFault>(owner.checkpoint_opening(opened.ticket)).code ==
                  b::DialogueCode::wrong_owner);
        });
        other.join();
        auto saving = take<b::DialogueWait>(owner.checkpoint_opening(opened.ticket));
        check(saving.ticket.operation == b::DialogueOperation::save_opening);
        check(take<b::DialogueFault>(owner.checkpoint_opening(opened.ticket)).code ==
              b::DialogueCode::stale);
        check(take<b::DialogueFault>(owner.preflight(opened.ticket)).code ==
              b::DialogueCode::stale);
        check(take<b::DialogueFault>(owner.preflight(saving.ticket)).code ==
              b::DialogueCode::stale);
        if (!proceed)
            check(!owner.stop(saving.ticket));
        auto persisted = take<b::DialogueOpened>(consumer.next(owner, saving));
        check(persisted.point && persisted.ticket != opened.ticket &&
              persisted.ticket.operation == b::DialogueOperation::preflight);
        check(take<b::DialogueFault>(owner.checkpoint_opening(persisted.ticket)).code ==
              b::DialogueCode::stale);
        auto durable = b::read_cold_restore(directory, descriptors());
        check(durable.code == b::ColdRestoreCode::prepared && durable.sequence == 1 &&
              durable.memory);
        if (conflict) {
            auto degraded = take<b::DialogueFault>(*persisted.point);
            check(degraded.code == b::DialogueCode::storage &&
                  std::get<p::Failure>(degraded.evidence).code == p::Code::stale);
            check(durable.memory->records->index().keys.empty());
        } else {
            auto point = take<b::DialogueCheckpoint>(*persisted.point);
            check(point.sequence == 1 && point.changed &&
                  durable.memory->records->is_active("admitted").seen);
        }
        if (proceed) {
            auto clarified = take<b::DialogueClarified>(
                owner.clarify(persisted.ticket,
                              {{"admission-followup", "clarification after admission",
                                "2026-12-07T00:00:00+00:00"}},
                              "2026-12-07T00:00:00+00:00"));
            check(clarified.changed);
            auto draft = consumer.draft(owner, owner.preflight(persisted.ticket));
            auto accepted = take<b::DialogueCloseReady>(owner.accept(draft.ticket));
            check(accepted.accepted && !accepted.round_point);
            auto before = b::read_cold_restore(directory, descriptors());
            check(before.sequence == 1 && before.memory &&
                  before.memory->records->is_active("admitted").seen);
            auto foreign = accepted.ticket;
            ++foreign.session;
            check(take<b::DialogueFault>(owner.seal_round(foreign)).code == b::DialogueCode::stale);
            std::thread outsider([&] {
                check(take<b::DialogueFault>(owner.seal_round(accepted.ticket)).code ==
                      b::DialogueCode::wrong_owner);
            });
            outsider.join();
            auto sealing = take<b::DialogueWait>(owner.seal_round(accepted.ticket));
            check(sealing.ticket.operation == b::DialogueOperation::save_round);
            check(take<b::DialogueFault>(owner.close_turn(accepted.ticket)).code ==
                  b::DialogueCode::stale);
            check(take<b::DialogueFault>(owner.seal_round(accepted.ticket)).code ==
                  b::DialogueCode::stale);
            check(take<b::DialogueFault>(owner.close_turn(sealing.ticket)).code ==
                  b::DialogueCode::stale);
            auto sealed = take<b::DialogueCloseReady>(consumer.next(owner, sealing));
            check(sealed.ticket != accepted.ticket && sealed.accepted == accepted.accepted &&
                  sealed.round_point);
            auto round = take<b::DialogueCheckpoint>(*sealed.round_point);
            check(round.sequence == 2 && round.changed);
            check(take<b::DialogueFault>(owner.seal_round(sealed.ticket)).code ==
                  b::DialogueCode::stale);
            auto observed = b::read_cold_restore(directory, descriptors());
            check(observed.code == b::ColdRestoreCode::prepared && observed.sequence == 2 &&
                  observed.memory && observed.memory->records->is_active("admitted").seen);
            auto messages = take<h::MessageSeries>(observed.memory->records->read_messages(
                "admitted", observed.memory->records->lookup("admitted").token));
            check(messages && !messages->empty() && messages->back()->role == ir::Role::assistant &&
                  std::get<ir::Text>(messages->back()->parts.front()).text ==
                      "private first answer");
            successful(
                take<b::DialogueTurn>(consumer.finish(&owner, owner.close_turn(sealed.ticket))), 3,
                "private first answer");
        } else {
            auto closing = take<b::DialogueCloseReady>(owner.preflight(persisted.ticket));
            check(!closing.accepted && !closing.round_point);
            check(take<b::DialogueFault>(owner.seal_round(closing.ticket)).code ==
                  b::DialogueCode::invalid);
            auto report =
                take<b::DialogueTurn>(consumer.finish(&owner, owner.close_turn(closing.ticket)));
            if (conflict) {
                check(report.cancelled && report.memory_closed && !report.history_accepted &&
                      report.persistence && !report.checkpoint);
            } else {
                rejected(std::move(report), 2, true, m::Extent::not_submitted);
            }
        }
        check(owner.close().closed);
        auto final = b::read_cold_restore(directory, descriptors());
        check(final.code == b::ColdRestoreCode::prepared &&
              final.sequence == (conflict  ? 1
                                 : proceed ? 3
                                           : 2) &&
              final.memory && !final.memory->records->is_active("admitted").seen);
        std::filesystem::remove_all(directory, ec);
        check(!ec);
        std::cout << "native dialogue lifecycle passed\n";
        return 0;
    }
    if (mode == "round-conflict") {
        auto key = p::runtime_key::resolve(directory, p::runtime_key::Policy::create_if_pristine);
        check(key.failure.ok() && key.key);
        b::DialogueOwner owner(directory, std::move(*key.key), descriptors(), 4);
        check(take<b::DialogueStarted>(consumer.finish(&owner, owner.start())).sequence == 0);
        auto generation = configure(owner, mount(argv[1], argv[2]));
        auto draft = consumer.draft(
            owner, owner.begin(input(owner, generation, "round-conflict", "private round", false)));
        auto accepted = take<b::DialogueCloseReady>(owner.accept(draft.ticket));
        check(accepted.accepted && !accepted.round_point);
        private_head(directory, false);
        auto sealing = take<b::DialogueWait>(owner.seal_round(accepted.ticket));
        auto sealed = take<b::DialogueCloseReady>(consumer.next(owner, sealing));
        check(sealed.accepted == accepted.accepted && sealed.round_point);
        auto degraded = take<b::DialogueFault>(*sealed.round_point);
        check(degraded.code == b::DialogueCode::storage &&
              std::get<p::Failure>(degraded.evidence).code == p::Code::stale);
        check(take<b::DialogueFault>(owner.seal_round(sealed.ticket)).code ==
              b::DialogueCode::stale);
        auto report =
            take<b::DialogueTurn>(consumer.finish(&owner, owner.close_turn(sealed.ticket)));
        check(report.history_accepted && report.memory_closed &&
              report.response == accepted.accepted && report.persistence && !report.checkpoint &&
              !report.failure && !report.cleanup && report.extent == m::Extent::submitted);
        check(owner.close().closed);
        auto durable = b::read_cold_restore(directory, descriptors());
        check(durable.code == b::ColdRestoreCode::prepared && durable.sequence == 1 &&
              durable.memory && durable.memory->records->index().keys.empty());
        std::filesystem::remove_all(directory, ec);
        check(!ec);
        std::cout << "native dialogue lifecycle passed\n";
        return 0;
    }
    if (mode == "storage-conflict") {
        auto key = p::runtime_key::resolve(directory, p::runtime_key::Policy::create_if_pristine);
        check(key.failure.ok() && key.key);
        b::DialogueOwner owner(directory, std::move(*key.key), descriptors(), 4);
        check(take<b::DialogueStarted>(consumer.finish(&owner, owner.start())).sequence == 0);
        auto generation = configure(owner, mount(argv[1], argv[2]));
        private_head(directory, false);
        auto value = take<b::DialogueTurn>(consumer.finish(
            &owner, owner.begin(input(owner, generation, "first", "first question", false))));
        check(value.memory_closed && value.history_accepted && value.response && value.joined &&
              !value.failure && !value.cleanup && !value.checkpoint && value.persistence &&
              std::get<p::Failure>(value.persistence->evidence).code == p::Code::stale &&
              std::get<p::Failure>(value.persistence->evidence).extent == p::Extent::not_applied);
        auto failure = take<b::DialogueFault>(owner.epoch());
        check(failure.code == b::DialogueCode::storage &&
              std::get<p::Failure>(failure.evidence).code == p::Code::stale &&
              std::get<p::Failure>(failure.evidence).extent == p::Extent::not_applied);
        check(owner.close().closed);
        auto original = b::read_cold_restore(directory, descriptors());
        check(original.code == b::ColdRestoreCode::prepared && original.sequence == 1 &&
              original.memory && original.memory->records->index().keys.empty());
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
        std::thread other([&] {
            check(take<b::DialogueFault>(owner.advance(start.ticket)).code ==
                  b::DialogueCode::wrong_owner);
        });
        other.join();
        auto started = take<b::DialogueStarted>(consumer.finish(&owner, start));
        check(!started.restored && started.sequence == 0);
        auto generation = configure(owner, mount(argv[1], argv[2]));
        if (failures) {
            auto cold = take<b::DialogueOpened>(owner.begin(
                input(owner, generation, "cancel-opening", "cancel before preflight", false)));
            auto opening_busy = owner.close_refusal();
            check(cold.ticket.operation == b::DialogueOperation::preflight && opening_busy &&
                  opening_busy->code == b::DialogueCode::busy);
            check(take<b::DialogueFault>(owner.submit(cold.ticket)).code == b::DialogueCode::stale);
            check(!owner.stop(cold.ticket));
            auto opening_close = take<b::DialogueCloseReady>(owner.preflight(cold.ticket));
            check(!opening_close.accepted);
            rejected(take<b::DialogueTurn>(
                         consumer.finish(&owner, owner.close_turn(opening_close.ticket))),
                     ++sequence, true, m::Extent::not_submitted);
            check(take<b::DialogueFault>(owner.preflight(cold.ticket)).code ==
                  b::DialogueCode::stale);
            auto bad = input(owner, generation, "stale", "stale catalogue", false);
            bad.policy.digest = std::string(64, 'b');
            rejected(take<b::DialogueTurn>(consumer.finish(&owner, owner.begin(std::move(bad)))),
                     ++sequence, false, m::Extent::not_submitted);
            auto opening = take<b::DialogueOpened>(
                owner.begin(input(owner, generation, "cancel-before", "cancel before", false)));
            auto cancel = take<b::DialogueWait>(owner.preflight(opening.ticket));
            check(!owner.stop(cancel.ticket));
            rejected(take<b::DialogueTurn>(consumer.finish(&owner, cancel)), ++sequence, true,
                     m::Extent::not_submitted);
            auto ready =
                consumer.prepare(owner, owner.begin(input(owner, generation, "cancel-prepared",
                                                          "cancel after preparation", false)));
            auto busy = owner.close_refusal();
            check(ready.ticket.operation == b::DialogueOperation::submit_generation && busy &&
                  busy->code == b::DialogueCode::busy);
            auto wrong = ready.ticket;
            ++wrong.sequence;
            check(take<b::DialogueFault>(owner.submit(wrong)).code == b::DialogueCode::stale);
            wrong = ready.ticket;
            wrong.operation = b::DialogueOperation::prepare;
            check(take<b::DialogueFault>(owner.submit(wrong)).code == b::DialogueCode::stale);
            check(take<b::DialogueFault>(owner.advance(ready.ticket)).code ==
                  b::DialogueCode::stale);
            std::thread foreign_prepare([&] {
                check(take<b::DialogueFault>(owner.submit(ready.ticket)).code ==
                      b::DialogueCode::wrong_owner);
            });
            foreign_prepare.join();
            check(!owner.stop(ready.ticket));
            auto closed = owner.submit(ready.ticket);
            check(take<b::DialogueFault>(owner.submit(ready.ticket)).code ==
                  b::DialogueCode::stale);
            rejected(take<b::DialogueTurn>(consumer.finish(&owner, std::move(closed))), ++sequence,
                     true, m::Extent::not_submitted);
            auto failed = take<b::DialogueTurn>(consumer.finish(
                &owner,
                owner.begin(input(owner, generation, "provider-fail", "provider failure", false))));
            check(failed.failure && std::holds_alternative<m::Failure>(failed.failure->evidence) &&
                  std::get<m::Failure>(failed.failure->evidence).kind == m::FailureKind::provider);
            rejected(std::move(failed), ++sequence, false, m::Extent::submitted);
            auto unsupported = take<b::DialogueTurn>(
                consumer.finish(&owner, owner.begin(input(owner, generation, "unsupported",
                                                          "unsupported response", false))));
            rejected(std::move(unsupported), ++sequence, false, m::Extent::submitted);
            auto stop = take<b::DialogueTurn>(consumer.finish(
                &owner,
                owner.begin(input(owner, generation, "cancel-after", "cancel after", false)),
                nullptr, true));
            rejected(std::move(stop), ++sequence, true, m::Extent::submitted);
            auto draft = consumer.draft(owner, owner.begin(input(owner, generation, "cancel-draft",
                                                                 "cancel joined draft", false)));
            check(draft.ticket.operation == b::DialogueOperation::accept_draft);
            auto wrong_draft = draft.ticket;
            wrong_draft.operation = b::DialogueOperation::close_record;
            check(take<b::DialogueFault>(owner.accept(wrong_draft)).code == b::DialogueCode::stale);
            check(!owner.stop(draft.ticket));
            auto closure = take<b::DialogueCloseReady>(owner.accept(draft.ticket));
            check(!closure.accepted && take<b::DialogueFault>(owner.accept(draft.ticket)).code ==
                                           b::DialogueCode::stale);
            auto canceled =
                take<b::DialogueTurn>(consumer.finish(&owner, owner.close_turn(closure.ticket)));
            check(canceled.joined.has_value());
            rejected(std::move(canceled), ++sequence, true, m::Extent::submitted);
        }
        auto outdated = input(owner, generation, "old-epoch", "must not be sent", stream);
        auto opening = take<b::DialogueOpened>(
            owner.begin(input(owner, generation, "first", "first question", stream)));
        check(opening.ticket.operation == b::DialogueOperation::preflight);
        auto wrong_opening = opening.ticket;
        wrong_opening.operation = b::DialogueOperation::submit_generation;
        check(take<b::DialogueFault>(owner.preflight(wrong_opening)).code ==
              b::DialogueCode::stale);
        check(take<b::DialogueFault>(owner.advance(opening.ticket)).code == b::DialogueCode::stale);
        std::thread foreign_opening([&] {
            check(take<b::DialogueFault>(owner.preflight(opening.ticket)).code ==
                  b::DialogueCode::wrong_owner);
        });
        foreign_opening.join();
        auto first_extra = take<b::DialogueClarified>(
            owner.clarify(opening.ticket,
                          {{"opening-clarification", "private opening clarification",
                            "2026-12-07T00:00:00+00:00"}},
                          "2026-12-07T00:00:00+00:00"));
        check(first_extra.changed);
        auto first = take<b::DialogueWait>(owner.preflight(opening.ticket));
        check(first.ticket.operation == b::DialogueOperation::prepare);
        check(take<b::DialogueFault>(owner.preflight(opening.ticket)).code ==
              b::DialogueCode::stale);
        auto clarified = take<b::DialogueClarified>(owner.clarify(
            first.ticket,
            {{"clarification-one", "private clarification", "2026-12-07T00:00:01+00:00"}},
            "2026-12-07T00:00:01+00:00"));
        check(clarified.changed);
        auto ready = consumer.prepare(owner, first);
        auto extra = take<b::DialogueClarified>(owner.clarify(
            ready.ticket,
            {{"clarification-two", "private later clarification", "2026-12-07T00:00:02+00:00"}},
            "2026-12-07T00:00:02+00:00"));
        check(extra.changed);
        auto remeasure = take<b::DialogueWait>(owner.submit(ready.ticket));
        check(remeasure.ticket.operation == b::DialogueOperation::prepare);
        check(take<b::DialogueFault>(owner.submit(ready.ticket)).code == b::DialogueCode::stale);
        auto old_stop = owner.stop(ready.ticket);
        check(old_stop && old_stop->code == b::DialogueCode::stale);
        auto successor = consumer.prepare(owner, std::move(remeasure));
        check(successor.ticket != ready.ticket);
        auto opened = take<b::DialogueWait>(owner.submit(successor.ticket));
        check(opened.ticket.operation == b::DialogueOperation::open);
        check(take<b::DialogueFault>(owner.submit(successor.ticket)).code ==
              b::DialogueCode::stale);
        std::string preview;
        auto draft = consumer.draft(owner, opened, &preview);
        auto durable_unchanged = [&] {
            auto observed = b::read_cold_restore(directory, descriptors());
            check(observed.sequence == sequence);
            check(sequence ? observed.code == b::ColdRestoreCode::prepared
                           : observed.code == b::ColdRestoreCode::absent);
        };
        durable_unchanged();
        auto busy = owner.close_refusal();
        check(draft.ticket.operation == b::DialogueOperation::accept_draft && busy &&
              busy->code == b::DialogueCode::busy);
        check(take<b::DialogueFault>(owner.close_turn(draft.ticket)).code ==
              b::DialogueCode::stale);
        check(take<b::DialogueFault>(owner.advance(draft.ticket)).code == b::DialogueCode::stale);
        std::thread foreign_draft([&] {
            check(take<b::DialogueFault>(owner.accept(draft.ticket)).code ==
                  b::DialogueCode::wrong_owner);
        });
        foreign_draft.join();
        auto closing = take<b::DialogueCloseReady>(owner.accept(draft.ticket));
        check(closing.ticket.operation == b::DialogueOperation::close_record && closing.accepted);
        check(std::get<ir::Text>(closing.accepted->message.parts.front()).text ==
              "private first answer");
        durable_unchanged();
        check(take<b::DialogueFault>(owner.accept(draft.ticket)).code == b::DialogueCode::stale);
        auto refused_stop = owner.stop(closing.ticket);
        check(refused_stop && refused_stop->code == b::DialogueCode::busy);
        auto foreign_close = closing.ticket;
        ++foreign_close.session;
        check(take<b::DialogueFault>(owner.close_turn(foreign_close)).code ==
              b::DialogueCode::stale);
        auto save = take<b::DialogueWait>(owner.close_turn(closing.ticket));
        check(save.ticket.operation == b::DialogueOperation::save);
        check(take<b::DialogueFault>(owner.close_turn(closing.ticket)).code ==
              b::DialogueCode::stale);
        successful(take<b::DialogueTurn>(consumer.finish(&owner, save, &preview)), ++sequence,
                   "private first answer");
        if (stream)
            check(preview == "private first answer");
        // The first cold pin supersedes the previously observed absent epoch.
        // In the failure fixture the pin already exists; explicitly alter the
        // observation rather than pretending a warm pin changed.
        if (failures)
            outdated.epoch.preamble = {};
        check(take<b::DialogueFault>(owner.begin(std::move(outdated))).code ==
              b::DialogueCode::stale);
        auto duplicate = take<b::DialogueTurn>(consumer.finish(
            &owner, owner.begin(input(owner, generation, "first", "duplicate", stream))));
        check(duplicate.failure && !duplicate.memory_closed && !duplicate.checkpoint &&
              duplicate.extent == m::Extent::not_submitted);
        check(owner.close().closed && owner.close().closed);
    }
    {
        auto key = p::runtime_key::resolve(directory, p::runtime_key::Policy::require_existing);
        check(key.failure.ok() && key.key);
        b::DialogueOwner owner(directory, std::move(*key.key), descriptors(), 4);
        auto started = take<b::DialogueStarted>(consumer.finish(&owner, owner.start()));
        check(started.restored && started.sequence == sequence &&
              !take<pr::EpochObservation>(owner.epoch()).cold());
        auto generation = configure(owner, mount(argv[1], argv[2]));
        successful(take<b::DialogueTurn>(consumer.finish(
                       &owner,
                       owner.begin(input(owner, generation, "second", "second question", stream)))),
                   ++sequence, "private second answer");
        check(owner.close().closed);
    }
    auto final = b::read_cold_restore(directory, descriptors());
    check(final.code == b::ColdRestoreCode::prepared && final.memory &&
          final.sequence == sequence && final.memory->records->index().keys.size() == sequence);
    auto cut = final.memory->cut->read();
    check(cut.status == h::Status::ok && cut.stamp && cut.stamp->whole == sequence &&
          cut.stamp->generation == 0);
    std::filesystem::remove_all(directory, ec);
    check(!ec);
    std::cout << "native dialogue lifecycle passed\n";
}
