#include "../include/pal_native/drain.hpp"
#include "../include/pal_native/storage/owner.hpp"
#include <utility>
#include "configuration_joiner.hpp"
#include "../include/pal_native/transfer.hpp"
#include "dialogue_session.hpp"
#include "../channel/command_menu_limits.hpp"
#include "../prompt/core_guidance.hpp"
#include "../control/command_lexer.hpp"
#include "../control/route_registry.hpp"
#include "../control/pending_control.hpp"
#include "../identity/read_lane.hpp"
#include "pal_native/archive_calendar.hpp"
#include <openssl/rand.h>
#include <array>
#include <chrono>
#include <string_view>
#include "pal_native/thread_affinity.hpp"
#include "pal_native/read_range.hpp"
#include "pal_native/variant_access.hpp"
#define SM_DEF "human_session_phase.inc"
#include "jacquard/machine.hpp"
#define SM_DEF "human_resident_control_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::bootstrap {
namespace m = model;

bool compact_complete(DialogueCompactReport const* value) noexcept {
    return value->ready && value->installed && !value->failure && !value->cleanup &&
           !value->candidate_failure && !value->cancelled && value->reconciliation &&
           value->checkpoint && value->checkpoint->transport.ok() &&
           value->checkpoint->reply.failure.ok();
}
namespace {
// Cold/control-only profile reads use the actual Identity repository and
// projection. L1, not this detached snapshot, owns the committed preamble.
class IdentitySource final {
    std::unique_ptr<identity::ReadLane> owner_;
    identity::PromptText current_;
    std::string archive_timezone_ = "UTC";
    using ProfileResult = std::variant<identity::PromptText, HumanIdentityEvidence>;
    static HumanIdentityEvidence storage_facts(identity::StorageReply value) {
        return {{}, value.code, value.extent, value.sqlite_code, value.cleanup_code};
    }
    static ProfileResult project(identity::ReadOutcome outcome) {
        if (std::holds_alternative<identity::ReadFailure>(outcome)) {
            auto failure = std::get<identity::ReadFailure>(transfer::move(outcome));
            auto transport = failure.transport;
            auto facts = failure.joined ? storage_facts(transfer::move(failure).joined.value())
                                        : HumanIdentityEvidence{};
            facts.transport.emplace(transport);
            return facts;
        }
        auto projected = std::get<identity::ServiceReply>(transfer::move(outcome));
        if (!projected.storage || !projected.snapshot.persona ||
            prompt::trim_render_text(projected.prompt.system).empty() ||
            !ir::valid_utf8(projected.prompt.system) ||
            !ir::valid_utf8(projected.prompt.developer)) {
            const bool invalid = bool(projected.storage);
            auto facts = storage_facts(transfer::move(projected).storage);
            facts.invalid_profile = invalid;
            return facts;
        }
        return transfer::move(projected).prompt;
    }
    using ProfileStep =
        std::variant<identity::PromptText, HumanIdentityEvidence, IdentityPromptWait>;

    identity::ReadOutcome perform(identity::ReadOperation operation,
                                  IdentityReceiptJoiner* joiner) {
        if (!owner_)
            return identity::ServiceReply{{identity::StorageCode::unavailable}};
        auto admitted = owner_->submit(operation);
        if (!admitted.failure.ok())
            return identity::ReadFailure{admitted.failure};
        for (;;) {
            auto received = owner_->take(admitted.ticket);
            if (received.ready) {
                if (!received.transport.ok())
                    return identity::ReadFailure{received.transport,
                                                 transfer::move(received).reply.storage};
                return transfer::move(received).reply;
            }
            if (!received.transport.ok())
                return owner_->failed_wait(admitted.ticket, received.transport.system
                                                                ? received.transport.system
                                                                : UV_EIO);
            if (auto error = joiner->wait_identity(owner_->wake_fd()))
                return owner_->failed_wait(admitted.ticket, error);
        }
    }

  public:
    [[nodiscard]] bool configure(std::string database, std::optional<std::string> fixture) {
        if (fixture) {
            if (!ir::valid_utf8(*fixture) || fixture->find('\0') != fixture->npos ||
                prompt::trim_render_text(*fixture).empty())
                return false;
            current_.system.assign(*transfer::move(fixture));
            return true;
        }
        lease::access::make_rw(owner_).assign(
            storage::try_owner<identity::ReadLane>(transfer::move(database)));
        if (!owner_ || !owner_->status().ok() || !owner_->storage_status())
            return false;
        auto calendar = owner_->archive_timezone();
        if (!calendar.storage)
            return false;
        if (calendar.timezone && !calendar.timezone->empty()) {
            namespace dates = persistence::archive_calendar;
            if (dates::resolve({*calendar.timezone, {}}).code == dates::Code::ok)
                archive_timezone_.assign(transfer::move(calendar).timezone.value());
            else
                std::fputs(
                    "Native identity: invalid configured archive timezone; using UTC (legacy calendar policy).\n",
                    stderr);
        }
        return true;
    }
    [[nodiscard]] bool initialize(bool cold, IdentityReceiptJoiner* joiner) {
        // Existing History is the authority for its fixed preamble. A broken
        // pending profile cannot block a restored warm epoch or direct switch.
        if (!owner_ || !cold)
            return true;
        auto candidate = read(joiner);
        if (!candidate)
            return false;
        install_reset(transfer::move(candidate).value());
        return true;
    }
    [[nodiscard]] bool persisted() const noexcept {
        return bool(owner_);
    }
    [[nodiscard]] std::string archive_timezone() const {
        return archive_timezone_;
    }
    [[nodiscard]] std::optional<identity::PromptText> read(IdentityReceiptJoiner* joiner) {
        if (!owner_)
            return current_;
        auto result = project(perform(identity::ReadOperation::prompt, joiner));
        if (std::holds_alternative<identity::PromptText>(result))
            return std::get<identity::PromptText>(transfer::move(result));
        return {};
    }
    [[nodiscard]] ProfileStep begin_prompt() {
        if (!owner_)
            return current_;
        auto admitted = owner_->submit(identity::ReadOperation::prompt);
        if (!admitted.failure.ok())
            return HumanIdentityEvidence{admitted.failure};
        return IdentityPromptWait{admitted.ticket.value, owner_->wake_fd()};
    }
    [[nodiscard]] ProfileStep resume_prompt(IdentityPromptWake wake) {
        if (!owner_ || wake.wait.fd != owner_->wake_fd() || !wake.wait.sequence)
            return HumanIdentityEvidence{persistence::Failure{persistence::Code::stale}};
        auto finish = [](identity::ReadOutcome value) -> ProfileStep {
            return std::visit([](auto result) -> ProfileStep { return result; },
                              project(transfer::move(value)));
        };
        if (wake.system)
            return finish(
                owner_->failed_wait(persistence::JournalNumber{wake.wait.sequence}, wake.system));
        auto received = owner_->take(persistence::JournalNumber{wake.wait.sequence});
        if (received.ready) {
            if (!received.transport.ok())
                return finish(identity::ReadFailure{received.transport,
                                                    transfer::move(received).reply.storage});
            return finish(transfer::move(received).reply);
        }
        if (!received.transport.ok())
            return finish(owner_->failed_wait(persistence::JournalNumber{wake.wait.sequence},
                                              received.transport.system ? received.transport.system
                                                                        : UV_EIO));
        return wake.wait;
    }
    ConfigurationReply configuration(bool refresh, IdentityReceiptJoiner* joiner) {
        auto result = perform(
            refresh ? identity::ReadOperation::refresh : identity::ReadOperation::inspect, joiner);
        return std::visit([](auto value) -> ConfigurationReply { return value; },
                          transfer::move(result));
    }
    ConfigurationStep begin_configuration(ConfigurationQuery query) {
        if (!owner_)
            return ConfigurationReply{identity::ServiceReply{{identity::StorageCode::unavailable}}};
        if (query != ConfigurationQuery::identity_inspect &&
            query != ConfigurationQuery::identity_refresh)
            return ConfigurationReply{ConfigurationUnavailable{}};
        auto admitted = owner_->submit(query == ConfigurationQuery::identity_refresh
                                           ? identity::ReadOperation::refresh
                                           : identity::ReadOperation::inspect);
        if (!admitted.failure.ok())
            return ConfigurationReply{identity::ReadFailure{admitted.failure}};
        return ConfigurationReadWait{query, admitted.ticket.value, owner_->wake_fd()};
    }
    ConfigurationStep resume_configuration(ConfigurationReadWake wake) {
        if (!owner_ || wake.wait.fd != owner_->wake_fd() || !wake.wait.sequence ||
            (wake.wait.query != ConfigurationQuery::identity_inspect &&
             wake.wait.query != ConfigurationQuery::identity_refresh))
            return ConfigurationReply{
                identity::ReadFailure{persistence::Failure{persistence::Code::stale}}};
        auto ticket = persistence::JournalNumber{wake.wait.sequence};
        if (wake.system)
            return ConfigurationReply{owner_->failed_wait(ticket, wake.system)};
        auto received = owner_->take(ticket);
        if (received.ready) {
            if (!received.transport.ok())
                return ConfigurationReply{identity::ReadFailure{
                    received.transport, transfer::move(received).reply.storage}};
            return ConfigurationReply{transfer::move(received).reply};
        }
        if (!received.transport.ok())
            return ConfigurationReply{owner_->failed_wait(
                ticket, received.transport.system ? received.transport.system : UV_EIO)};
        return wake.wait;
    }
    bool close() {
        return !owner_ || owner_->close().ok();
    }
    void install_reset(identity::PromptText value) {
        current_.system.assign(std::exchange(value.system, {}));
        current_.developer.assign(transfer::move(value).developer);
    }
    void retire_cold() {
        if (owner_)
            install_reset({});
    }
    // Warm epochs describe the existing fragments without copying their text.
    [[nodiscard]] static std::vector<prompt::EpochContribution>
    identity_fragments(bool with_persona) {
        std::vector<prompt::EpochContribution> result;
        result.reserve(with_persona ? 2 : 1);
        result.push_back({{"identity", "system", "", "", 10, 0, true, false, false},
                          {"identity.prompt.default", "", false, false},
                          {},
                          {}});
        if (with_persona)
            result.push_back(
                {{"persona", "developer", "Pal Persona Defaults", "", 11, 0, true, false, false},
                 {"identity.prompt.default", "", false, false},
                 {},
                 {}});
        return result;
    }
    [[nodiscard]] static std::vector<prompt::EpochContribution>
    cold_authors(identity::PromptText text) {
        auto result = identity_fragments(!text.developer.empty());
        result.front().text.emplace(std::exchange(text.system, {}));
        if (!text.developer.empty())
            result.back().text.emplace(transfer::move(text).developer);
        return result;
    }
    [[nodiscard]] std::vector<prompt::EpochContribution> contributions(bool cold) const {
        return cold ? cold_authors(current_) : identity_fragments(!current_.developer.empty());
    }
};
std::optional<ir::MessageBatch> fixed_prompt(std::string epoch,
                                             std::vector<prompt::EpochContribution> contributions) {
    auto prepared =
        prompt::prepare_fixed_epoch(transfer::move(epoch), transfer::move(contributions));
    if (auto* batch = std::get_if<ir::MessageBatch>(&prepared); batch && *batch)
        return std::get<ir::MessageBatch>(transfer::move(prepared));
    return {};
}
std::optional<std::string> identifier() {
    unsigned char bytes[16];
    if (RAND_bytes(bytes, sizeof(bytes)) != 1)
        return {};
    std::string result;
    constexpr char hex[] = "0123456789abcdef";
    for (auto byte : bytes) {
        result += hex[byte >> 4];
        result += hex[byte & 15];
    }
    return result;
}

// Parse a side question identically in serial and concurrent human
// entry. The caller still must be a trusted, correlated human adapter.
bool valid_human_text(std::string_view text) noexcept {
    return text.size() <= 1024 * 1024 && ir::valid_utf8(text) && text.find('\0') == text.npos;
}
std::optional<std::string> side_question_body(std::string raw_text) {
    auto raw = std::string_view(raw_text);
    std::size_t at = 0;
    while (at < raw.size() && !utf8::consume_whitespace(raw, &at)) {
    }
    auto tail = raw.substr(at);
    auto begin = utf8::first_nonspace(tail);
    if (begin == tail.size())
        return {};
    return std::string(tail.substr(begin));
}
std::optional<std::string> side_question(std::string text) {
    if (!valid_human_text(text) || !control::slash_candidate(text, false))
        return {};
    auto command = control::lex_command(transfer::move(text));
    if (command.name != "btw")
        return {};
    return side_question_body(transfer::move(command).raw);
}
}
HumanSideStart HumanSideIngress::open(DialogueOwner* owner, prompt::EpochObservation epoch,
                                      std::string text, std::string now, bool transient) {
    auto id = identifier();
    if (!id)
        return HumanFailed{HumanError::turn_prepare};
    auto policy = recipe_.policy;
    policy.timestamp.assign(now);
    auto contributions = epoch.cold() ? recipe_.cold : recipe_.warm;
    return owner->begin({*id, *id + "-user", transfer::move(text), transfer::move(now),
                         *id + "-assistant", "pal:resident:ordinary", transfer::move(epoch),
                         transfer::move(contributions), prompt::RuntimePlacement::history,
                         transfer::move(policy), recipe_.surface, recipe_.limits,
                         recipe_.timeout_ms, recipe_.stream, transient});
}
std::optional<DialogueStep> HumanSideIngress::finish(DialogueOwner* owner, DialogueJoiner* joiner,
                                                     DialogueStep step) {
    return joiner->join(owner, transfer::move(step), JoinScope{nullptr, this});
}
HumanSideStart HumanSideIngress::begin(DialogueOwner* owner, HumanLine input) {
    if (!input.scope || input.scope == scope_)
        return HumanFailed{HumanError::invalid_input};
    auto text = side_question(transfer::move(input).text);
    if (!text)
        return HumanRefused{HumanRefusal::unknown_command};
    auto now = dialogue_timestamp();
    if (!now)
        return HumanFailed{HumanError::timestamp};
    auto observed = owner->side_epoch();
    if (std::holds_alternative<DialogueFault>(observed))
        return HumanFailed{
            HumanError::turn_prepare, {}, std::get<DialogueFault>(transfer::move(observed))};
    return open(owner, std::get<prompt::EpochObservation>(transfer::move(observed)),
                *transfer::move(text), *transfer::move(now), true);
}
namespace {
enum class Command : std::uint64_t {
    confirm = 1,
    quit,
    compact,
    think,
    model,
    reset,
    interrupt,
    status,
    control,
    btw,
    refresh_model,
    log,
    memory_review,
    cache_policy
};
// Independent domain mounts share only the human control publication
// authority. A command declares its owner explicitly at the catalogue.
enum class CommandDomain : std::size_t { resident, model, memory, review, cache, count };
constexpr std::array<std::string_view, static_cast<std::size_t>(CommandDomain::count)>
    command_domains{"native.control.resident", "native.control.model", "native.control.memory",
                    "native.control.memory-review", "native.control.cache-reminder"};
constexpr std::size_t domain_index(CommandDomain domain) noexcept {
    return static_cast<std::size_t>(domain);
}
struct CommandDeclaration {
    Command command;
    CommandDomain domain;
    std::string_view name, usage, description;
    std::array<std::string_view, 2> aliases{};
    HumanControlRoute ingress = HumanControlRoute::catalogue;
    bool public_menu = true;
    std::string_view panel_label{};
};
// One declaration is the source of both publication and presentation.
// The catalogue cannot advertise a command whose exact route was not mounted.
constexpr std::array human_commands{
    CommandDeclaration{
        Command::btw,
        CommandDomain::resident,
        "btw",
        "/btw <question>",
        "Ask a temporary read-only side question without adding to conversation history.",
        {},
        HumanControlRoute::side_question},
    CommandDeclaration{Command::control, CommandDomain::resident, "control", "/control",
                       "Show the control panel and command help."},
    CommandDeclaration{Command::status,
                       CommandDomain::resident,
                       "status",
                       "/status",
                       "Show Pal activity, queued messages, active LLM, and usage statistics.",
                       {},
                       HumanControlRoute::status,
                       true,
                       "Pal Status"},
    CommandDeclaration{Command::interrupt,
                       CommandDomain::resident,
                       "interrupt",
                       "/interrupt",
                       "Interrupt the current active turn in this scope.",
                       {},
                       HumanControlRoute::interrupt,
                       true,
                       "Interrupt"},
    CommandDeclaration{Command::model,
                       CommandDomain::model,
                       "model",
                       "/model [<endpoint> [<effort>] | refresh]",
                       "Show or update the active LLM model for future turns.",
                       {},
                       HumanControlRoute::catalogue,
                       true,
                       "Model"},
    CommandDeclaration{Command::refresh_model,
                       CommandDomain::model,
                       "refresh_llm_endpoint",
                       "/refresh_llm_endpoint",
                       "Refresh LLM endpoint topology from the local database for future turns.",
                       {"refresh_llm_endpoints", "llm_refresh"},
                       HumanControlRoute::catalogue,
                       true,
                       "Refresh LLM"},
    CommandDeclaration{Command::log,
                       CommandDomain::resident,
                       "log",
                       "/log [start|end]",
                       "Show or update prompt debug logging for future turns.",
                       {},
                       HumanControlRoute::catalogue,
                       true,
                       "Log"},
    CommandDeclaration{Command::think,
                       CommandDomain::model,
                       "think",
                       "/think [<level>]",
                       "Show or update the think level for future turns.",
                       {},
                       HumanControlRoute::catalogue,
                       true,
                       "Think"},
    CommandDeclaration{Command::cache_policy,
                       CommandDomain::cache,
                       "cache_policy",
                       "/cache_policy [reminder|keep-alive]",
                       "Show or switch idle cache policy.",
                       {},
                       HumanControlRoute::catalogue,
                       true,
                       "Cache Policy"},
    CommandDeclaration{Command::compact,
                       CommandDomain::memory,
                       "compact",
                       "/compact [<timezone>]",
                       "Manually trigger memory compaction.",
                       {},
                       HumanControlRoute::catalogue,
                       true,
                       "Compact"},
    CommandDeclaration{
        Command::reset,
        CommandDomain::memory,
        "reset",
        "/reset [all | confirm <request-id>]",
        "Open memory reset confirmation for this scope (add 'all' to also clear the personal background card).",
        {},
        HumanControlRoute::catalogue,
        true,
        "Reset Memory"},
    CommandDeclaration{Command::confirm,
                       CommandDomain::model,
                       "confirm",
                       "/confirm",
                       "Confirm the pending model-switch advice.",
                       {},
                       HumanControlRoute::catalogue,
                       false},
    CommandDeclaration{Command::quit,
                       CommandDomain::resident,
                       "quit",
                       "/quit",
                       "Close the private dialogue session.",
                       {},
                       HumanControlRoute::quit,
                       false},
    CommandDeclaration{Command::memory_review,
                       CommandDomain::review,
                       "memory_review",
                       "/memory_review [batch_id]",
                       "Review or resume a memory proposal batch.",
                       {},
                       HumanControlRoute::review_open,
                       true,
                       "Memory proposals"}};

// Slot-indexed compile-time descriptors, separate from display order.
// A route pin is still required; this table never admits a name by itself.
constexpr auto command_slots = [] {
    std::array<std::optional<CommandDeclaration>, human_commands.size() + 1> values{};
    for (auto declaration : human_commands) {
        auto slot = static_cast<std::size_t>(declaration.command);
        if (!slot || slot >= values.size() || values[slot] ||
            domain_index(declaration.domain) >= command_domains.size())
            return decltype(values){};
        values[slot].emplace(declaration);
    }
    return values;
}();
static_assert([] {
    for (std::size_t i = 1; i < command_slots.size(); ++i)
        if (!command_slots[i])
            return false;
    return true;
}());

bool selected_command(Command command, HumanSessionOptions options) noexcept {
    return (command != Command::memory_review || options.review) &&
           (command != Command::cache_policy ||
            options.cache_control == CacheControlMount::configured);
}

std::optional<HumanLogRequest> log_request(std::vector<std::string> args) {
    if (args.empty())
        return HumanLogRequest{};
    if (args.size() != 1)
        return {};
    for (auto c = args[0].begin(); c != args[0].end(); ++c)
        if (*c >= 'A' && *c <= 'Z')
            *c = static_cast<char>(*c + ('a' - 'A'));
    if (args[0] == "start")
        return HumanLogRequest{true};
    if (args[0] == "end")
        return HumanLogRequest{false};
    return {};
}
std::optional<Command> declared_command(std::string_view name) {
    if (name.empty())
        return {};
    for (auto declaration = human_commands.cbegin(); declaration != human_commands.cend();
         ++declaration) {
        if (declaration->name == name ||
            std::ranges::find(declaration->aliases, name) != declaration->aliases.end())
            return declaration->command;
    }
    return {};
}
HumanControlPlan command_plan(control::CommandLexeme command, std::optional<Command> kind) {
    auto found = read_range::first(human_commands.begin(), human_commands.end(),
                                   [kind](auto const* row) { return kind == row->command; });
    if (found == human_commands.end())
        return {HumanControlRoute::catalogue, transfer::move(command).raw};
    auto route = found->ingress;
    if (route == HumanControlRoute::side_question) {
        auto question = side_question_body(std::exchange(command.raw, {}));
        if (!question)
            return {HumanControlRoute::invalid_side_question, {}};
        return {route, *transfer::move(question)};
    }
    if (route == HumanControlRoute::review_open) {
        if (command.arguments.size() > 1)
            return {HumanControlRoute::invalid_review, {}};
        return {route, command.arguments.empty() ? std::string{}
                                                 : std::exchange(command.arguments.front(), {})};
    }
    if (!command.arguments.empty())
        route = HumanControlRoute::catalogue;
    return {route,
            std::exchange(command.raw, {}),
            {},
            kind == Command::control && command.arguments.empty(),
            kind == Command::compact && command.arguments.empty()};
}
template <class T> T* receipt(HumanControlEvidence* result) {
    return result->receipt ? std::get_if<T>(&result->receipt->value) : nullptr;
}
// Only consume the validated alternative, retaining the full evidence on refusal.
template <class T> T take_receipt(HumanControlEvidence exchange) {
    return std::get<T>(transfer::move(exchange).receipt.value().value);
}
HumanControlEvidence evidence(std::optional<DialogueStep> step) {
    if (!step)
        return {};
    if (std::holds_alternative<DialogueControlReceipt>(*step))
        return {std::get<DialogueControlReceipt>(transfer::move(step).value()), {}};
    if (std::holds_alternative<DialogueFault>(*step))
        return {{}, std::get<DialogueFault>(transfer::move(step).value())};
    return {};
}
HumanControlEvidence control(DialogueOwner* owner, DialogueJoiner* joiner,
                             DialogueControlInput input) {
    return evidence(joiner->finish(owner, owner->control(transfer::move(input))));
}
HumanReply catalogue_exchange(DialogueOwner* owner, DialogueJoiner* joiner,
                              HumanCatalogueOperation operation) {
    auto input = std::visit([](auto value) -> DialogueControlInput { return value; },
                            std::exchange(operation.input, {}));
    return human_catalogue_reply(transfer::move(operation).expected,
                                 joiner->finish(owner, owner->control(transfer::move(input))));
}
}
HumanCatalogueOperation human_catalogue_view(std::uint64_t generation) {
    return {m::HostCatalogueViewQuery{generation}, {HumanCatalogueCommand::list_models, {}}};
}
HumanCatalogueOperation human_target_effort(std::uint64_t generation, std::string endpoint,
                                            std::string timestamp) {
    auto expected = endpoint;
    return {m::HostCatalogueEffortRead{generation, transfer::move(endpoint), false,
                                       transfer::move(timestamp)},
            {HumanCatalogueCommand::target_effort, transfer::move(expected)}};
}
HumanCatalogueOperation human_current_effort(std::uint64_t generation, std::string timestamp) {
    return {m::HostCatalogueEffortRead{generation, {}, false, transfer::move(timestamp)},
            {HumanCatalogueCommand::current_effort, {}}};
}
HumanCatalogueOperation human_commit_effort(std::uint64_t generation, std::string level,
                                            std::string timestamp) {
    return {m::HostCatalogueEffortCommit{
                generation, {}, transfer::move(level), transfer::move(timestamp)},
            {HumanCatalogueCommand::commit_effort, {}}};
}
static std::optional<HumanCatalogueOperation> human_cache_policy(std::vector<std::string> args,
                                                                 std::string timestamp) {
    m::cache_configuration::Patch patch;
    if (!args.empty()) {
        if (args.size() != 1)
            return {};
        if (args.front() == "reminder")
            patch.mode.emplace(m::cache_configuration::Mode::reminder);
        else if (args.front() == "keep-alive")
            patch.mode.emplace(m::cache_configuration::Mode::keep_alive);
        else
            return {};
    }
    auto expected = patch.mode;
    return HumanCatalogueOperation{
        m::cache_configuration::Command{transfer::move(patch), transfer::move(timestamp)},
        {HumanCatalogueCommand::cache_policy, {}, expected}};
}
HumanReply human_catalogue_reply(HumanCatalogueExpectation expected,
                                 std::optional<DialogueStep> step) {
    auto exchange = evidence(transfer::move(step));
    switch (expected.command) {
    case HumanCatalogueCommand::list_models: {
        auto* value = receipt<m::HostCatalogueViewReceipt>(&exchange);
        if (!value || value->code != m::HostCatalogCode::ok)
            return HumanFailed{HumanError::catalogue_view, transfer::move(exchange)};
        return take_receipt<m::HostCatalogueViewReceipt>(transfer::move(exchange));
    }
    case HumanCatalogueCommand::target_effort: {
        auto* value = receipt<m::HostCatalogueEffortReadReceipt>(&exchange);
        if (!value || value->code != m::HostCatalogCode::ok || !value->storage ||
            value->storage.extent != m::settings::Extent::not_applied)
            return HumanFailed{HumanError::effort_read, transfer::move(exchange)};
        if (value->rejected)
            return HumanRefused{HumanRefusal::effort, transfer::move(exchange)};
        if (value->entries.empty())
            return HumanRefused{HumanRefusal::unknown_endpoint, transfer::move(exchange)};
        if (value->entries.size() != 1 || value->entries.front().endpoint != expected.endpoint)
            return HumanFailed{HumanError::effort_read, transfer::move(exchange)};
        return take_receipt<m::HostCatalogueEffortReadReceipt>(transfer::move(exchange));
    }
    case HumanCatalogueCommand::current_effort: {
        auto* value = receipt<m::HostCatalogueEffortReadReceipt>(&exchange);
        if (!value || value->code != m::HostCatalogCode::ok || !value->storage)
            return HumanFailed{HumanError::effort_read, transfer::move(exchange)};
        if (!expected.endpoint.empty() &&
            (value->entries.size() != 1 || value->entries.front().endpoint != expected.endpoint))
            return HumanRefused{HumanRefusal::no_confirmation};
        if (value->entries.empty() && !value->rejected)
            return HumanRefused{HumanRefusal::no_active_model, transfer::move(exchange)};
        return take_receipt<m::HostCatalogueEffortReadReceipt>(transfer::move(exchange));
    }
    case HumanCatalogueCommand::cache_policy: {
        auto* value = receipt<m::HostCacheConfigurationObservation>(&exchange);
        if (!value)
            return HumanFailed{HumanError::cache_policy, transfer::move(exchange)};
        auto const* config = &value->configuration;
        auto extent =
            expected.cache_mode ? m::settings::Extent::committed : m::settings::Extent::not_applied;
        if (config->storage &&
            (!config->current || !config->previous || config->storage.extent != extent ||
             (expected.cache_mode && config->current->mode != *expected.cache_mode)))
            return HumanFailed{HumanError::cache_policy, transfer::move(exchange)};
        // Failed storage receipts retain their exact extent in the human presentation.
        return take_receipt<m::HostCacheConfigurationObservation>(transfer::move(exchange));
    }
    case HumanCatalogueCommand::commit_effort: {
        auto* value = receipt<m::HostCatalogueEffortReceipt>(&exchange);
        if (!value || value->code != m::HostCatalogCode::ok || !value->setting.storage ||
            !value->setting.view || value->setting.storage.extent != m::settings::Extent::committed)
            return HumanRefused{HumanRefusal::effort, transfer::move(exchange)};
        return take_receipt<m::HostCatalogueEffortReceipt>(transfer::move(exchange));
    }
    }
    return HumanFailed{HumanError::not_ready, transfer::move(exchange)};
}
std::optional<std::string> human_side_question(std::string text) {
    return side_question(transfer::move(text));
}
std::optional<HumanImmediateControl> immediate_control(HumanControlRoute route) noexcept {
    switch (route) {
    case HumanControlRoute::status:
        return HumanImmediateControl::status;
    case HumanControlRoute::interrupt:
        return HumanImmediateControl::interrupt;
    case HumanControlRoute::side_question:
        return HumanImmediateControl::side_question;
    default:
        return {};
    }
}
std::optional<HumanImmediateControl> human_immediate_candidate(std::string text) {
    if (!valid_human_text(text) || !control::slash_candidate(text, false))
        return {};
    auto command = control::lex_command(transfer::move(text));
    auto kind = declared_command(command.name);
    auto plan = command_plan(transfer::move(command), kind);
    if (plan.compact)
        return HumanImmediateControl::compact;
    return immediate_control(plan.route);
}

HumanReply human_text_result(std::optional<DialogueStep> step) {
    if (!step)
        return HumanFailed{HumanError::turn_wait};
    if (std::holds_alternative<DialogueFault>(*step))
        return HumanFailed{
            HumanError::turn, {}, std::get<DialogueFault>(transfer::move(step).value())};
    if (std::holds_alternative<DialogueTurn>(*step))
        return std::get<DialogueTurn>(transfer::move(step).value());
    return HumanFailed{HumanError::turn};
}
class HumanDialogueSession::Impl final {
    struct Phase final : jacquard::HumanSessionPhase::Machine<Phase> {

        using Hooks = jacquard::overload<jacquard::no_hook, jacquard::allow_all>;
    };
    static_assert(Phase::validate_rulebook());
    using S = Phase::State;
    using E = Phase::Event;
    struct ResidentPhase final : jacquard::HumanResidentControlPhase::Machine<ResidentPhase> {

        using Hooks = jacquard::overload<jacquard::no_hook, jacquard::allow_all>;
    };
    static_assert(ResidentPhase::validate_rulebook());
    using RS = ResidentPhase::State;
    using RE = ResidentPhase::Event;
    ResidentPhase resident_phase_;

    const ThreadAffinity owner_{};
    Phase phase_;
    HumanSessionOptions options_;
    std::unique_ptr<IdentitySource> identity_;
    port::Owner<HumanModelRefreshSource> refresh_source_;
    control::RouteRegistry routes_;
    std::map<std::uint64_t, PluginCommands> plugin_commands_;

  public:
    PluginCommandReceipt publish_plugin_commands(PluginCommands update,
                                                 PluginPublishBarrier barrier) {
        using Code = execution::GateCode;
        if (!on_owner())
            return {Code::wrong_worker};
        if (!controls_mounted() || phase_.state() != S::Ready)
            return {Code::wrong_phase};
        if (update.owner.empty() || !valid_human_text(update.owner))
            return {Code::invalid};
        auto old = plugin_commands_.find(update.previous_mount);
        if (update.previous_mount) {
            if (old == plugin_commands_.end())
                return {Code::withdrawn};
            if (old->second.owner != update.owner)
                return {Code::wrong_mount};
        } else if (read_range::any(plugin_commands_.begin(), plugin_commands_.end(),
                                   [owner = std::string_view(update.owner)](auto const* row) {
                                       return row->second.owner == owner;
                                   }))
            return {Code::conflict};
        if (update.declarations.empty() && update.actions.empty() && update.interactions.empty()) {
            if (!update.previous_mount)
                return {Code::invalid};
            auto candidate = routes_;
            auto result = candidate.withdraw(update.previous_mount);
            if (result.code == Code::ok) {
                if (barrier && !barrier())
                    return {Code::io_error};
                lease::access::make_rw(routes_).assign(transfer::move(candidate));
                plugin_commands_.erase(old);
            }
            return {result.code};
        }
        if (!update.binding_generation)
            return {Code::invalid};
        // Reserve space for retained visible commands only. Replacement releases
        // its own rows in the candidate, without modifying the live catalogue.
        std::size_t visible = 0;
        for (auto declaration : human_commands)
            if (declaration.public_menu && selected_command(declaration.command, options_) &&
                channel::menu_description_present(declaration.description))
                ++visible;
        for (auto group = plugin_commands_.begin(); group != plugin_commands_.end(); ++group)
            if (group->first != update.previous_mount)
                for (auto row = group->second.declarations.cbegin();
                     row != group->second.declarations.cend(); ++row)
                    if (row->info.public_menu &&
                        channel::menu_description_present(row->info.description))
                        ++visible;
        control::Contribution contribution{"plugin:" + update.owner, {}};
        std::set<std::uint64_t> slots;
        std::uint64_t parser_slot = 0;
        for (auto key = update.interactions.cbegin(); key != update.interactions.cend(); ++key) {
            if (!valid_human_text(*key) || control::trim(*key) != *key)
                return {Code::invalid};
            contribution.routes.push_back({control::RouteKind::interaction, *key, ++parser_slot});
        }
        for (auto command = update.declarations.begin(); command != update.declarations.end();
             ++command) {
            if (!command->interaction_key.empty() &&
                std::ranges::find(update.interactions, command->interaction_key) ==
                    update.interactions.end())
                return {Code::invalid};
            auto* info = &command->info;
            if (!command->slot || !slots.insert(command->slot).second ||
                !valid_human_text(info->description) || !valid_human_text(info->usage))
                return {Code::invalid};
            if (!valid_human_text(command->panel_label) || command->panel_label.size() > 256 ||
                !valid_human_text(info->name))
                return {Code::invalid};
            info->name.assign(control::name_token(std::exchange(info->name, {})));
            if (info->name.empty())
                return {Code::invalid};
            if (info->public_menu && channel::menu_description_present(info->description)) {
                if (!channel::valid_menu_entry(info->name, info->description))
                    return {Code::invalid};
                if (++visible > channel::command_menu_capacity)
                    return {Code::full};
            }
            if (info->usage.empty())
                info->usage.assign("/" + info->name);
            auto add = [out = &contribution.routes, slot = command->slot](std::string name) {
                // Reserve even optional domain commands when their owner is absent.
                if (declared_command(name))
                    return false;
                out->push_back({control::RouteKind::command, transfer::move(name), slot});
                return true;
            };
            if (!add(info->name))
                return {Code::conflict};
            std::vector<std::string> normalized;
            for (auto value = command->aliases.begin(); value != command->aliases.end(); ++value) {
                if (!valid_human_text(*value))
                    return {Code::invalid};
                auto alias = control::name_token(std::exchange(*value, {}));
                if (alias.empty() || alias == info->name)
                    continue;
                if (!add(alias))
                    return {Code::conflict};
                normalized.push_back(transfer::move(alias));
            }
            lease::access::make_rw(command->aliases).assign(transfer::move(normalized));
        }
        slots.clear();
        for (auto action = update.actions.begin(); action != update.actions.end(); ++action) {
            if (!valid_human_text(action->kind) || !action->slot ||
                !slots.insert(action->slot).second ||
                (action->access != execution::GateMode::shared &&
                 action->access != execution::GateMode::exclusive))
                return {Code::invalid};
            action->kind.assign(control::trim(std::exchange(action->kind, {})));
            contribution.routes.push_back({control::RouteKind::action, action->kind, action->slot});
        }
        std::vector<control::MountNumber> retired;
        if (update.previous_mount)
            retired.push_back({update.previous_mount});
        std::vector<control::Contribution> batch;
        batch.push_back(transfer::move(contribution));
        auto candidate = routes_;
        auto result = candidate.replace_batch(transfer::move(retired), transfer::move(batch));
        if (result.code != Code::ok)
            return {result.code};
        auto mount = result.mounts.front().value;
        std::map<std::uint64_t, PluginCommands> pending;
        auto previous = update.previous_mount;
        pending.emplace(mount, transfer::move(update));
        if (barrier && !barrier())
            return {Code::io_error};
        lease::access::make_rw(routes_).assign(transfer::move(candidate));
        plugin_commands_.erase(previous);
        plugin_commands_.merge(pending);
        return {Code::ok, mount};
    }
    PluginActionResolution resolve_plugin_action(PluginActionQuery query) const {
        using Code = execution::GateCode;
        if (!on_owner())
            return Code::wrong_worker;
        if (phase_.state() != S::Ready)
            return Code::wrong_phase;
        if (query.target_scope != query.source.owner)
            return Code::wrong_mount;
        auto mount = query.source.mount;
        auto command_slot = query.source.slot;
        if (!admits_plugin_command(std::exchange(query.source, {})))
            return Code::withdrawn;
        auto pin = routes_.resolve({control::RouteKind::action, transfer::move(query).kind});
        if (pin.code != Code::ok)
            return pin.code;
        if (pin.mount != mount)
            return Code::wrong_mount;
        auto const* group = &plugin_commands_.find(mount)->second;
        auto command =
            std::ranges::find(group->declarations, command_slot, &PluginCommandDeclaration::slot);
        if (command == group->declarations.end())
            return Code::invalid;
        auto const* actions = &group->actions;
        auto found = std::ranges::find(*actions, pin.slot, &PluginActionDeclaration::slot);
        if (found == actions->end())
            return Code::invalid;
        auto result = *found;
        result.require_confirmation = command->require_confirmation;
        return result;
    }
    bool admits_plugin_command(PluginCommandCall call) const {
        if (!on_owner() || phase_.state() != S::Ready)
            return false;
        auto it = plugin_commands_.find(call.mount);
        if (it == plugin_commands_.end() || it->second.owner != call.owner ||
            it->second.binding_generation != call.binding_generation ||
            !routes_.matches({{control::RouteKind::command, std::exchange(call.name, {})},
                              call.mount,
                              call.slot}))
            return false;
        if (!call.from_panel)
            return call.interaction_key.empty() && !call.interaction_slot &&
                   call.interaction_id.empty();
        auto const* rows = &it->second.declarations;
        auto row = std::ranges::find(*rows, call.slot, &PluginCommandDeclaration::slot);
        if (row == rows->end() || row->panel_label.empty() ||
            row->interaction_key != call.interaction_key)
            return false;
        if (call.interaction_key.empty())
            return !call.interaction_slot;
        return !call.interaction_id.empty() &&
               routes_.matches(
                   {{control::RouteKind::interaction, std::exchange(call.interaction_key, {})},
                    call.mount,
                    call.interaction_slot});
    }

  private:
    std::array<std::uint64_t, command_domains.size()> command_mounts_{};
    std::uint64_t generation_ = 0, scope_ = 0;
    [[nodiscard]] bool controls_mounted() const noexcept {
        return command_mounts_[domain_index(CommandDomain::resident)] != 0;
    }
    [[nodiscard]] std::optional<Command> bound_command(control::RoutePin pin) const noexcept {
        if (pin.code != execution::GateCode::ok || !pin.mount || !pin.slot ||
            pin.slot >= command_slots.size())
            return {};
        auto declaration = command_slots[pin.slot];
        if (!declaration || pin.mount != command_mounts_[domain_index(declaration->domain)])
            return {};
        return declaration->command;
    }
    // Registry owns confirmation admission; the detached payload only binds
    // the exact registry token to its domain ticket.
    enum class DraftKind { selection, reset };
    struct Draft {
        DraftKind kind;
        std::string request;
        DialogueTicket ticket;
        std::uint64_t token;
        std::string choice_token{}, cancel_token{};
        bool clear_personal = false;
    };
    control::PendingControls pending_;
    std::optional<Draft> draft_;
    // Menus bind only catalogued human Model/Think choices or fixed
    // Control panel operations. The physical layer cannot provide command
    // text, endpoint/level arguments, or domain callback authority.
    struct MenuEndpoint {
        std::string endpoint;
        bool active;
    };
    struct MenuTargetEffort {
        std::string endpoint, level;
    };
    struct MenuCurrentEffort {
        std::string endpoint, level;
    };
    struct MenuBackToModels {};
    struct MenuBackToPanel {};
    struct PanelCommand {
        Command command;
        std::string argument{};
    };
    using MenuAction =
        std::variant<MenuEndpoint, MenuTargetEffort, MenuCurrentEffort, MenuBackToModels,
                     MenuBackToPanel, PanelCommand, PluginCommandCall>;
    struct MenuBinding {
        std::string token;
        MenuAction action;
    };
    struct MenuDraft {
        std::string identity;
        std::uint64_t token, generation;
        std::vector<MenuBinding> bindings;
        HumanMenuKind kind;
    };
    std::optional<MenuDraft> menu_;
    static control::PendingKey menu_key(std::uint64_t scope, HumanMenuKind kind) {
        return {std::to_string(scope),
                kind == HumanMenuKind::model ? "model_menu" : "control_panel"};
    }
    static std::uint64_t menu_clock() noexcept {
        auto ticks = std::chrono::duration_cast<std::chrono::milliseconds>(
                         std::chrono::steady_clock::now().time_since_epoch())
                         .count();
        return ticks > 0 ? static_cast<std::uint64_t>(ticks) : 0;
    }
    [[nodiscard]] control::PendingCode discard_menu() {
        if (!menu_)
            return control::PendingCode::ok;
        auto retired = pending_.transition({menu_key(scope_, menu_->kind), menu_->identity,
                                            menu_->token, control::PendingEvent::remove, 0});
        if (retired.code != control::PendingCode::ok)
            return retired.code;
        if (retired.retired != menu_->token || retired.stage != control::PendingStage::absent)
            return control::PendingCode::invalid;
        menu_.reset();
        return control::PendingCode::ok;
    }
    using MenuSelection = std::variant<MenuAction, HumanRefused, HumanFailed>;
    MenuSelection select_menu(HumanMenuChoice input, std::uint64_t scope) {
        if (scope != scope_ || !menu_ || menu_->generation != generation_ ||
            input.identity != menu_->identity || input.kind != menu_->kind || input.token.empty())
            return HumanRefused{HumanRefusal::no_confirmation};
        auto found = std::ranges::find(menu_->bindings, input.token, &MenuBinding::token);
        if (found == menu_->bindings.end())
            return HumanRefused{HumanRefusal::no_confirmation};
        auto now = menu_clock();
        if (!now)
            return HumanFailed{HumanError::timestamp};
        auto begun = pending_.transition({menu_key(scope_, menu_->kind), menu_->identity,
                                          menu_->token, control::PendingEvent::begin, now});
        if (begun.code == control::PendingCode::expired) {
            auto retired = pending_.transition({menu_key(scope_, menu_->kind), menu_->identity,
                                                menu_->token, control::PendingEvent::expire, now});
            if (retired.code != control::PendingCode::ok || retired.retired != menu_->token ||
                retired.stage != control::PendingStage::absent)
                return pending_failure(retired.code == control::PendingCode::ok
                                           ? control::PendingCode::invalid
                                           : retired.code);
            menu_.reset();
            return HumanRefused{HumanRefusal::no_confirmation};
        }
        if (begun.code != control::PendingCode::ok ||
            begun.stage != control::PendingStage::executing)
            return pending_failure(begun.code == control::PendingCode::ok
                                       ? control::PendingCode::invalid
                                       : begun.code);
        auto action = std::exchange(found->action, {});
        if (auto code = discard_menu(); code != control::PendingCode::ok)
            return pending_failure(code);
        return action;
    }
    static control::CommandLexeme menu_command(MenuAction action) {
        return std::visit(
            [](auto value) -> control::CommandLexeme {
                using T = std::decay_t<decltype(value)>;
                if constexpr (std::is_same_v<T, MenuEndpoint>) {
                    if (value.active)
                        return {true, "think", {}, {}};
                    return {true, "model", {transfer::move(value).endpoint}, {}};
                } else if constexpr (std::is_same_v<T, MenuTargetEffort>)
                    return {true,
                            "model",
                            {std::exchange(value.endpoint, {}), transfer::move(value).level},
                            {}};
                else if constexpr (std::is_same_v<T, MenuCurrentEffort>)
                    return {true, "think", {transfer::move(value).level}, {}};
                else if constexpr (std::is_same_v<T, MenuBackToPanel>)
                    return {true, "control", {}, {}};
                else if constexpr (std::is_same_v<T, MenuBackToModels>)
                    return {true, "model", {}, {}};
                else
                    return {false, {}, {}, {}};
            },
            transfer::move(action));
    }
    using MenuProjection = std::variant<std::optional<HumanMenuCard>, HumanFailed>;
    struct MenuReply {
        HumanReply body;
        HumanResidentReply finish(Impl* session, MenuProjection projection) {
            if (std::holds_alternative<HumanFailed>(projection))
                return session->resident_finish(std::get<HumanFailed>(transfer::move(projection)));
            auto result = session->resident_finish(std::exchange(body, {}));
            auto menu = std::get<std::optional<HumanMenuCard>>(transfer::move(projection));
            if (menu)
                result.menu.emplace(transfer::move(menu).value());
            return result;
        }
        HumanResidentReply panel(Impl* session) {
            return finish(session, session->publish_panel(&body));
        }
        HumanResidentReply catalogue(Impl* session, HumanCatalogueCommand command,
                                     bool from_models) {
            return finish(session, session->publish_menu(command, &body, from_models));
        }
    };
    MenuProjection publish_menu(HumanCatalogueCommand command, HumanReply const* reply,
                                bool from_models) {
        std::vector<std::pair<std::string, MenuAction>> choices;
        if (auto* view = std::get_if<m::HostCatalogueViewReceipt>(reply);
            view && command == HumanCatalogueCommand::list_models) {
            if (view->generation != generation_)
                return HumanFailed{HumanError::catalogue_view};
            for (auto entry = view->entries.cbegin(); entry != view->entries.cend(); ++entry) {
                auto label = entry->model;
                if (entry->public_summary) {
                    auto parsed = ir::parse_json(*entry->public_summary);
                    auto* row = std::get_if<ir::Json>(&parsed);
                    if (row && row->is_object() && (*row)["endpoint_id"] == entry->endpoint &&
                        (*row)["display_name"].is_string() && (*row)["display_name"] != "")
                        label.assign((*row)["display_name"].get<std::string>());
                }
                if (label.empty())
                    label.assign(entry->endpoint);
                else if (label != entry->endpoint)
                    label += " (" + entry->endpoint + ")";
                if (label.size() > 247)
                    label.assign(entry->endpoint);
                bool active = view->selected == entry->endpoint;
                choices.emplace_back((active ? "[active] " : "") + label,
                                     MenuEndpoint{entry->endpoint, active});
            }
            choices.emplace_back("Back", MenuBackToPanel{});
        } else if (auto* view = std::get_if<m::HostCatalogueEffortReadReceipt>(reply);
                   view && (command == HumanCatalogueCommand::target_effort ||
                            command == HumanCatalogueCommand::current_effort)) {
            if (view->entries.size() != 1)
                return std::optional<HumanMenuCard>{};
            auto const* entry = &view->entries.front();
            for (auto level = entry->levels.cbegin(); level != entry->levels.cend(); ++level) {
                if (command == HumanCatalogueCommand::target_effort)
                    choices.emplace_back(*level, MenuTargetEffort{entry->endpoint, *level});
                else
                    choices.emplace_back((entry->effective == *level ? "[active] " : "") + *level,
                                         MenuCurrentEffort{entry->endpoint, *level});
            }
            if (command == HumanCatalogueCommand::target_effort || from_models)
                choices.emplace_back("Back to models", MenuBackToModels{});
            else
                choices.emplace_back("Back", MenuBackToPanel{});
        }
        if (command == HumanCatalogueCommand::cache_policy) {
            auto* view = std::get_if<m::HostCacheConfigurationObservation>(reply);
            if (!view || !view->configuration.storage || !view->configuration.current)
                return std::optional<HumanMenuCard>{};
            bool keep =
                view->configuration.current->mode == m::cache_configuration::Mode::keep_alive;
            choices.emplace_back(keep ? "reminder" : "> reminder",
                                 PanelCommand{Command::cache_policy, "reminder"});
            choices.emplace_back(keep ? "> keep-alive" : "keep-alive",
                                 PanelCommand{Command::cache_policy, "keep-alive"});
            choices.emplace_back("Back", PanelCommand{Command::control});
            return publish_choices(HumanMenuKind::panel, transfer::move(choices));
        }
        return publish_choices(HumanMenuKind::model, transfer::move(choices));
    }
    MenuProjection publish_panel(HumanReply const* reply) {
        auto* catalogue = std::get_if<HumanCommandCatalog>(reply);
        if (!catalogue)
            return std::optional<HumanMenuCard>{};
        std::vector<std::pair<std::string, MenuAction>> choices;
        for (auto row = catalogue->commands.cbegin(); row != catalogue->commands.cend(); ++row) {
            auto kind = declared_command(row->name);
            if (!kind) {
                auto pin = routes_.resolve({control::RouteKind::command, row->name});
                auto it = plugin_commands_.find(pin.mount);
                if (pin.code != execution::GateCode::ok || it == plugin_commands_.end())
                    return HumanFailed{HumanError::catalogue_view};
                auto const* group = &it->second;
                auto item = std::ranges::find(group->declarations, pin.slot,
                                              &PluginCommandDeclaration::slot);
                if (item == group->declarations.end() || item->info.name != row->name)
                    return HumanFailed{HumanError::catalogue_view};
                if (!item->panel_label.empty()) {
                    PluginCommandCall call{
                        group->owner, row->name, pin.mount, group->binding_generation,
                        pin.slot,     {},        true,      item->interaction_key};
                    if (!call.interaction_key.empty()) {
                        auto parser = routes_.resolve(
                            {control::RouteKind::interaction, call.interaction_key});
                        if (parser.code != execution::GateCode::ok || parser.mount != pin.mount)
                            return HumanFailed{HumanError::catalogue_view};
                        call.interaction_slot = parser.slot;
                    }
                    choices.emplace_back(item->panel_label, transfer::move(call));
                }
                continue;
            }
            auto declaration = command_slots[static_cast<std::size_t>(*kind)];
            if (!declaration || declaration->name != row->name)
                return HumanFailed{HumanError::catalogue_view};
            if (!declaration->panel_label.empty())
                choices.emplace_back(std::string(declaration->panel_label), PanelCommand{*kind});
        }
        return publish_choices(HumanMenuKind::panel, transfer::move(choices));
    }
    MenuProjection publish_choices(HumanMenuKind kind,
                                   std::vector<std::pair<std::string, MenuAction>> choices) {
        if (draft_ || menu_)
            return pending_failure(control::PendingCode::busy);
        // Presentation is optional for empty or exceptionally large catalogs.
        // The full text view remains authoritative, never truncated.
        if (choices.empty() || choices.size() > 128 ||
            read_range::any(choices.begin(), choices.end(), [](auto const* row) {
                return row->first.empty() || row->first.size() > 256;
            }))
            return std::optional<HumanMenuCard>{};
        auto id = identifier();
        // Browsing is bounded by replacement, scope and generation, not reading speed.
        if (!id)
            return HumanFailed{HumanError::pending_control};
        HumanMenuCard card{
            (kind == HumanMenuKind::model ? "model_menu_" : "control_panel_") + *id, {}, kind};
        MenuDraft pending{card.identity, 0, generation_, {}, kind};
        for (auto choice : transfer::Drain{transfer::move(choices)}) {
            auto token = identifier();
            if (!token || std::ranges::find(pending.bindings, *token, &MenuBinding::token) !=
                              pending.bindings.end())
                return HumanFailed{HumanError::pending_control};
            card.buttons.push_back({std::exchange(choice.first, {}), *token});
            pending.bindings.push_back(
                {transfer::move(token).value(), transfer::move(choice).second});
        }
        auto opened = pending_.publish({menu_key(scope_, kind), card.identity,
                                        std::numeric_limits<std::uint64_t>::max(), true,
                                        control::PendingStage::waiting});
        if (opened.code != control::PendingCode::ok)
            return pending_failure(opened.code);
        if (!opened.token || opened.retired || opened.stage != control::PendingStage::waiting)
            return pending_failure(control::PendingCode::invalid);
        pending.token = opened.token;
        menu_.emplace(transfer::move(pending));
        return std::optional<HumanMenuCard>{transfer::move(card)};
    }
    static control::PendingKey key(std::uint64_t scope, DraftKind kind) {
        return {std::to_string(scope), kind == DraftKind::selection ? "model_switch" : "reset"};
    }
    static HumanFailed pending_failure(control::PendingCode code) {
        return {HumanError::pending_control, {}, {}, code};
    }
    [[nodiscard]] control::PendingCode discard(DraftKind kind) {
        if (!draft_ || draft_->kind != kind)
            return control::PendingCode::ok;
        auto result = pending_.transition(
            {key(scope_, kind), draft_->request, draft_->token, control::PendingEvent::remove, 0});
        if (result.code != control::PendingCode::ok)
            return result.code;
        if (result.retired != draft_->token || result.stage != control::PendingStage::absent)
            return control::PendingCode::invalid;
        draft_.reset();
        return control::PendingCode::ok;
    }
    [[nodiscard]] control::PendingCode discard_all() {
        if (draft_)
            return discard(draft_->kind);
        return discard_menu();
    }
    [[nodiscard]] control::PendingCode publish(DraftKind kind, std::string request,
                                               DialogueTicket ticket, control::PendingStage stage,
                                               std::string choice_token) {
        if (draft_ || menu_)
            return control::PendingCode::busy;
        // Reset keeps its own domain permit. Only a pending model confirmation
        // needs a clock here. Never time out work after accepting the choice.
        auto deadline = std::numeric_limits<std::uint64_t>::max();
        if (kind == DraftKind::selection) {
            constexpr std::uint64_t window_ms = 5 * 60 * 1000;
            auto now = menu_clock();
            if (!now || now > deadline - window_ms)
                return control::PendingCode::invalid;
            deadline = now + window_ms;
        }
        auto receipt = pending_.publish({key(scope_, kind), request, deadline, true, stage});
        if (receipt.code != control::PendingCode::ok)
            return receipt.code;
        if (!receipt.token || receipt.retired || receipt.stage != stage)
            return control::PendingCode::invalid;
        draft_.emplace(Draft{kind, transfer::move(request), ticket, receipt.token,
                             transfer::move(choice_token)});
        return control::PendingCode::ok;
    }
    [[nodiscard]] control::PendingReceipt observe(DraftKind kind) const {
        auto receipt = pending_.lookup(key(scope_, kind));
        if (receipt.code != control::PendingCode::ok)
            return draft_ && draft_->kind == kind
                       ? control::PendingReceipt{control::PendingCode::invalid}
                       : receipt;
        if (!draft_ || draft_->kind != kind || receipt.token != draft_->token)
            return {control::PendingCode::invalid};
        return receipt;
    }
    [[nodiscard]] control::PendingReceipt accept_selection() {
        auto facts = observe(DraftKind::selection);
        if (facts.code != control::PendingCode::ok)
            return facts;
        auto now = menu_clock();
        if (!now)
            return {control::PendingCode::invalid};
        auto retired = pending_.transition({key(scope_, DraftKind::selection), draft_->request,
                                            draft_->token, control::PendingEvent::expire, now});
        if (retired.code == control::PendingCode::not_due)
            return facts;
        if (retired.code != control::PendingCode::ok)
            return retired;
        if (retired.retired != draft_->token || retired.stage != control::PendingStage::absent)
            return {control::PendingCode::invalid};
        draft_.reset();
        return {control::PendingCode::missing};
    }
    [[nodiscard]] control::PendingCode consume_draft(DraftKind kind) {
        auto facts = observe(kind);
        if (facts.code != control::PendingCode::ok)
            return facts.code;
        if ((kind == DraftKind::reset && facts.stage != control::PendingStage::waiting) ||
            (kind == DraftKind::selection && facts.stage != control::PendingStage::confirm &&
             facts.stage != control::PendingStage::think))
            return control::PendingCode::invalid;
        if (facts.stage == control::PendingStage::confirm) {
            auto confirmed = pending_.transition({key(scope_, kind), draft_->request, draft_->token,
                                                  control::PendingEvent::confirm, 0});
            if (confirmed.code != control::PendingCode::ok)
                return confirmed.code;
            if (confirmed.stage != control::PendingStage::think || !confirmed.confirmed)
                return control::PendingCode::invalid;
        }
        auto begun = pending_.transition(
            {key(scope_, kind), draft_->request, draft_->token, control::PendingEvent::begin, 0});
        if (begun.code != control::PendingCode::ok)
            return begun.code;
        if (begun.stage != control::PendingStage::executing)
            return control::PendingCode::invalid;
        return discard(kind);
    }
    bool on_owner() const noexcept {
        return owner_.here();
    }
    HumanReply refresh_models(DialogueOwner* owner, DialogueJoiner* joiner) {
        if (!refresh_source_)
            return HumanRefreshSourceRefused{HumanRefreshSourceError::unavailable};
        auto source = refresh_source_->read();
        if (auto* failure = std::get_if<HumanRefreshSourceError>(&source))
            return HumanRefreshSourceRefused{*failure};
        return refresh_result(control(
            owner, joiner,
            DialogueCatalogueRefreshRequest{
                {generation_, std::get<m::HostEndpointPolicyQuery>(transfer::move(source))}}));
    }
    HumanReply refresh_result(HumanControlEvidence exchange) {
        auto* refreshed = receipt<m::HostCatalogueRefreshReceipt>(&exchange);
        if (!refreshed)
            return HumanFailed{HumanError::refresh_wait, transfer::move(exchange)};
        if ((refreshed->published ? generation_ == std::numeric_limits<std::uint64_t>::max() ||
                                        refreshed->generation != generation_ + 1
                                  : refreshed->generation != generation_) ||
            (refreshed->code == m::HostCatalogueRefreshCode::ok &&
             (!refreshed->published || !refreshed->ready))) {
            // Preserve actual publication evidence even when the session cannot
            // admit the returned generation. Never report a fictitious rollback.
            refreshed->ready = false;
            refreshed->code = refreshed->published ? m::HostCatalogueRefreshCode::post_commit
                                                   : m::HostCatalogueRefreshCode::stale;
            return take_receipt<m::HostCatalogueRefreshReceipt>(transfer::move(exchange));
        }
        if (refreshed->published)
            generation_ = refreshed->generation;
        return take_receipt<m::HostCatalogueRefreshReceipt>(transfer::move(exchange));
    }
    [[nodiscard]] std::vector<prompt::EpochContribution>
    next_authors(std::vector<prompt::EpochContribution> authors) const {
        if (identity_->persisted() && options_.tool_guidance)
            return prompt::with_tool_authors(transfer::move(authors), options_.tool_guidance());
        return authors;
    }
    [[nodiscard]] std::vector<prompt::EpochContribution>
    persisted_authors(identity::PromptText text) const {
        return next_authors(
            prompt::with_core_fixed_authors(IdentitySource::cold_authors(transfer::move(text))));
    }
    [[nodiscard]] std::vector<prompt::EpochContribution> configured_authors(bool cold) const {
        auto result = identity_->contributions(cold);
        if (cold && identity_->persisted())
            return prompt::with_core_fixed_authors(transfer::move(result));
        return result;
    }
    m::policy::Request policy() const {
        return {options_.fallback_output,
                {},
                {},
                {},
                ir::ThinkingSelection::configured,
                {m::policy::Configured::unresolved, {}},
                m::policy::OutputSource::fallback};
    }
    static m::budget::Surface surface(bool advice) {
        ir::Policy value;
        value.tool_choice.assign("none");
        return {transfer::move(value), {}, advice ? "" : "pal:resident", "", ""};
    }
    m::budget::Limits limits() const {
        return {0, 0, 0, options_.context_margin, 0, 0, false, false, false, true};
    }

    std::optional<DialogueFault> clear_reset(DialogueOwner* owner) {
        return owner->cancel_reset_offer();
    }
    struct ResetOfferPresentation {
        HumanReply reply;
        bool discard = false;
    };
    static std::optional<bool> reset_offer_scope(std::vector<std::string> const* args) {
        if (args->empty())
            return false;
        if (args->size() != 1)
            return {};
        std::string flag = (*args)[0];
        for (auto ch = flag.begin(); ch != flag.end(); ++ch)
            if (*ch >= 'A' && *ch <= 'Z')
                *ch = static_cast<char>(*ch + ('a' - 'A'));
        if (flag == "all")
            return true;
        return {};
    }
    ResetOfferPresentation
    reset_offer_result(std::variant<DialogueResetOffer, DialogueFault> offered) {
        if (std::holds_alternative<DialogueFault>(offered))
            return {HumanResetRefused{std::get<DialogueFault>(transfer::move(offered))}};
        auto offer = std::get<DialogueResetOffer>(offered);
        if (!draft_ || draft_->ticket != offer.ticket ||
            draft_->clear_personal != offer.clear_personal) {
            if (auto code = discard(DraftKind::reset); code != control::PendingCode::ok)
                return {pending_failure(code), true};
            auto id = identifier();
            if (!id)
                return {HumanFailed{HumanError::reset_prepare}, true};
            auto code = publish(DraftKind::reset, "reset_" + *transfer::move(id), offer.ticket,
                                control::PendingStage::waiting, {});
            if (code != control::PendingCode::ok)
                return {pending_failure(code), true};
            draft_->clear_personal = offer.clear_personal;
        }
        auto facts = observe(DraftKind::reset);
        if (facts.code != control::PendingCode::ok || facts.stage != control::PendingStage::waiting)
            return {pending_failure(facts.code == control::PendingCode::ok
                                        ? control::PendingCode::invalid
                                        : facts.code),
                    true};
        // A newly presented card always has fresh opaque choices, even when
        // the same textual reset offer is renewed by the domain.
        auto confirm = identifier(), cancel = identifier();
        if (!confirm || !cancel || *confirm == *cancel) {
            auto code = discard(DraftKind::reset);
            return {code == control::PendingCode::ok
                        ? HumanReply{HumanFailed{HumanError::reset_prepare}}
                        : HumanReply{pending_failure(code)},
                    true};
        }
        draft_->choice_token.assign(*transfer::move(confirm));
        draft_->cancel_token.assign(*transfer::move(cancel));
        return {HumanResetOffered{draft_->request, offer.sequence, draft_->choice_token,
                                  draft_->cancel_token, offer.clear_personal}};
    }
    using ResetApproval = std::variant<DialogueResetInput, HumanRefused, HumanFailed>;
    ResetApproval reset_approval(std::vector<std::string> args) {
        if (args.size() != 2)
            return HumanRefused{HumanRefusal::unknown_command};
        for (auto ch = args[0].begin(); ch != args[0].end(); ++ch)
            if (*ch >= 'A' && *ch <= 'Z')
                *ch = static_cast<char>(*ch + ('a' - 'A'));
        if (args[0] != "confirm")
            return HumanRefused{HumanRefusal::unknown_command};
        auto facts = observe(DraftKind::reset);
        if (facts.code == control::PendingCode::missing)
            return HumanRefused{HumanRefusal::no_confirmation};
        if (facts.code != control::PendingCode::ok)
            return pending_failure(facts.code);
        if (draft_->request != args[1])
            return HumanRefused{HumanRefusal::no_confirmation};
        auto permit = *draft_;
        if (auto code = consume_draft(DraftKind::reset); code != control::PendingCode::ok)
            return pending_failure(code);
        return DialogueResetInput{permit.ticket, std::exchange(permit.request, {}),
                                  identity_->archive_timezone(), permit.clear_personal};
    }
    HumanReply reset_control(DialogueOwner* owner, DialogueJoiner* joiner,
                             std::vector<std::string> args) {
        if (auto code = discard(DraftKind::selection); code != control::PendingCode::ok)
            return pending_failure(code);
        if (auto clear_personal = reset_offer_scope(&args)) {
            auto offered = reset_offer_result(owner->offer_reset(*clear_personal));
            if (offered.discard)
                if (auto cleanup = clear_reset(owner))
                    return HumanFailed{HumanError::reset_prepare, {}, transfer::move(cleanup)};
            return transfer::move(offered).reply;
        }
        auto approved = reset_approval(transfer::move(args));
        if (std::holds_alternative<HumanFailed>(approved))
            return std::get<HumanFailed>(transfer::move(approved));
        if (std::holds_alternative<HumanRefused>(approved))
            return std::get<HumanRefused>(transfer::move(approved));
        // Validate the next cold prompt before accepting a destructive context
        // change. A warm epoch may still use its existing committed profile.
        auto profile = identity_->read(joiner->receipts());
        if (!profile) {
            if (auto cleanup = clear_reset(owner))
                return HumanFailed{HumanError::reset_prepare, {}, transfer::move(cleanup)};
            return HumanRefused{HumanRefusal::identity_profile};
        }
        auto submitted = owner->reset(std::get<DialogueResetInput>(transfer::move(approved)));
        if (std::holds_alternative<DialogueFault>(submitted))
            return HumanResetRefused{std::get<DialogueFault>(transfer::move(submitted))};
        return reset_result(joiner->finish(owner, transfer::move(submitted)),
                            *transfer::move(profile));
    }
    HumanReply reset_result(std::optional<DialogueStep> step, identity::PromptText profile) {
        if (!step)
            return HumanFailed{HumanError::reset_wait};
        if (std::holds_alternative<DialogueFault>(*step))
            return HumanFailed{
                HumanError::reset_wait, {}, std::get<DialogueFault>(transfer::move(step).value())};
        auto* report = std::get_if<DialogueResetReport>(&*step);
        if (!report)
            return HumanFailed{HumanError::reset_wait};
        if (report->ready && (report->published || report->already_empty))
            identity_->install_reset(transfer::move(profile));
        return std::get<DialogueResetReport>(transfer::move(step).value());
    }

    HumanReply confirm(DialogueOwner* owner, DialogueJoiner* joiner, std::string now) {
        auto facts = accept_selection();
        if (facts.code == control::PendingCode::missing)
            return HumanRefused{HumanRefusal::no_confirmation};
        if (facts.code != control::PendingCode::ok)
            return pending_failure(facts.code);
        DialogueConfirmSelection confirmed{draft_->ticket, transfer::move(now)};
        if (facts.stage == control::PendingStage::confirm) {
            auto id = identifier();
            if (!id)
                return HumanFailed{HumanError::handoff_prepare};
            std::optional<std::vector<prompt::EpochContribution>> successor;
            if (identity_->persisted()) {
                auto profile = identity_->read(joiner->receipts());
                if (!profile) {
                    if (auto code = discard(DraftKind::selection); code != control::PendingCode::ok)
                        return pending_failure(code);
                    return HumanRefused{HumanRefusal::identity_profile};
                }
                successor.emplace(persisted_authors(transfer::move(profile).value()));
            }
            confirmed.handoff.emplace(DialogueHandoffOptions{
                *transfer::move(id), identity_->archive_timezone(), options_.compact_ms,
                transfer::move(successor), options_.review});
        }
        if (auto code = consume_draft(DraftKind::selection); code != control::PendingCode::ok)
            return pending_failure(code);
        return selection_result(joiner->finish(owner, owner->control(transfer::move(confirmed))));
    }

    HumanReply selection_result(std::optional<DialogueStep> step) {
        if (!step)
            return HumanFailed{HumanError::selection_wait};
        if (auto* report = std::get_if<DialogueHandoffReport>(&*step)) {
            if (report->compact && compact_complete(&*report->compact))
                identity_->retire_cold();
            return std::get<DialogueHandoffReport>(transfer::move(step).value());
        }
        auto* returned = std::get_if<DialogueControlReceipt>(&*step);
        auto* selected =
            returned ? std::get_if<m::HostSelectionReceipt>(&returned->value) : nullptr;
        if (!selected || selected->code != m::HostSelectionCode::ok ||
            !selected->settings_committed || !selected->published || !selected->setting.view ||
            !selected->setting.storage ||
            selected->setting.storage.extent != m::settings::Extent::committed) {
            return HumanFailed{HumanError::selection_commit, evidence(transfer::move(step))};
        }
        return std::get<m::HostSelectionReceipt>(
            std::get<DialogueControlReceipt>(transfer::move(step).value()).value);
    }

    HumanReply compact(DialogueOwner* owner, DialogueJoiner* joiner, std::string now,
                       std::string timezone) {
        auto id = identifier();
        if (!id)
            return HumanFailed{HumanError::compact_prepare};
        auto profile = identity_->read(joiner->receipts());
        if (!profile)
            return HumanRefused{HumanRefusal::identity_profile};
        std::optional<std::vector<prompt::EpochContribution>> successor;
        if (identity_->persisted())
            successor.emplace(persisted_authors(transfer::move(profile).value()));
        return compact_result(joiner->finish(
            owner,
            owner->compact({*transfer::move(id), transfer::move(now), transfer::move(timezone),
                            generation_, policy(), limits(), options_.compact_ms,
                            transfer::move(successor), options_.review})));
    }
    HumanReply compact_result(std::optional<DialogueStep> step) {
        if (!step)
            return HumanFailed{HumanError::compact_wait};
        if (std::holds_alternative<DialogueFault>(*step))
            return HumanCompactRefused{std::get<DialogueFault>(transfer::move(step).value())};
        if (auto* done = std::get_if<DialogueCompactReport>(&*step)) {
            if (compact_complete(done))
                identity_->retire_cold();
            return std::get<DialogueCompactReport>(transfer::move(step).value());
        }
        return HumanFailed{HumanError::compact_result};
    }

    HumanReply think(DialogueOwner* owner, DialogueJoiner* joiner, std::string now,
                     std::vector<std::string> args) {
        return catalogue_exchange(owner, joiner,
                                  args.empty()
                                      ? human_current_effort(generation_, transfer::move(now))
                                      : human_commit_effort(generation_, std::exchange(args[0], {}),
                                                            transfer::move(now)));
    }

    HumanReply model_control(DialogueOwner* owner, DialogueJoiner* joiner, std::string now,
                             std::vector<std::string> args) {
        if (args.empty())
            return catalogue_exchange(owner, joiner, human_catalogue_view(generation_));
        if (args.size() == 1)
            return catalogue_exchange(
                owner, joiner,
                human_target_effort(generation_, std::exchange(args[0], {}), transfer::move(now)));
        auto endpoint = std::exchange(args[0], {});
        auto exchange =
            control(owner, joiner, m::HostCatalogueRouteQuery{generation_, endpoint, false});
        auto work = switch_payload(transfer::move(endpoint), std::exchange(args[1], {}),
                                   transfer::move(exchange), owner->epoch());
        if (std::holds_alternative<HumanFailed>(work))
            return std::get<HumanFailed>(transfer::move(work));
        if (std::holds_alternative<HumanRefused>(work))
            return std::get<HumanRefused>(transfer::move(work));
        return switch_result(
            control(owner, joiner, std::get<DialogueSwitchRequest>(transfer::move(work))), false);
    }

    using EpochResult = std::variant<prompt::EpochObservation, DialogueFault>;
    using SwitchPayload = std::variant<DialogueSwitchRequest, HumanRefused, HumanFailed>;
    SwitchPayload switch_payload(std::string endpoint, std::string level,
                                 HumanControlEvidence exchange, EpochResult observed) {
        auto* route = receipt<m::HostCatalogueBindingReceipt>(&exchange);
        auto* epoch = std::get_if<prompt::EpochObservation>(&observed);
        if (!epoch)
            return HumanFailed{HumanError::epoch, transfer::move(exchange)};
        if (!route || route->code != m::HostCatalogCode::ok || !route->binding ||
            route->binding->endpoint != endpoint)
            return HumanRefused{HumanRefusal::unknown_endpoint, transfer::move(exchange)};
        auto target = std::exchange(route->binding, {}).value();
        std::optional<ir::MessageBatch> fixed;
        if (epoch->cold()) {
            auto prepared = fixed_prompt(epoch->epoch, next_authors(configured_authors(true)));
            if (!prepared)
                return HumanFailed{HumanError::fixed_prompt};
            fixed.emplace(transfer::move(prepared).value());
        }
        return DialogueSwitchRequest{std::exchange(target.endpoint, {}),
                                     transfer::move(level),
                                     std::exchange(target.digest, {}),
                                     generation_,
                                     policy(),
                                     surface(true),
                                     limits(),
                                     transfer::move(fixed)};
    }
    HumanReply switch_result(HumanControlEvidence exchange, bool model_menu) {
        auto* assessed = receipt<m::HostCatalogueSwitchReceipt>(&exchange);
        if (!assessed || assessed->admission.code != m::HostCatalogCode::ok ||
            !assessed->admission.storage ||
            assessed->admission.result.decision.code != m::policy::Code::ok ||
            !assessed->admission.replay_pin || !assessed->assessment ||
            assessed->assessment->code != m::budget::Code::ok)
            return HumanRefused{HumanRefusal::switch_advice, transfer::move(exchange)};
        auto* result = &*exchange.receipt;
        if (result->confirmation_refusal) {
            exchange.fault.emplace(std::exchange(result->confirmation_refusal, {}).value());
            return HumanRefused{HumanRefusal::switch_advice, transfer::move(exchange)};
        }
        if (!result->target)
            return HumanRefused{HumanRefusal::switch_advice, transfer::move(exchange)};
        const bool available = result->confirmable || result->compact_confirmable;
        std::optional<HumanModelChoice> card;
        std::string back_token;
        if (available) {
            auto id = identifier(), token = identifier();
            if (!id || !token)
                return HumanFailed{HumanError::pending_control};
            if (model_menu) {
                auto back = identifier();
                if (!back || *back == *token)
                    return HumanFailed{HumanError::pending_control};
                back_token.assign(*transfer::move(back));
            }
            card.emplace(HumanModelChoice{"model_switch_" + *id, *transfer::move(token)});
            auto code = publish(DraftKind::selection, card->identity, result->ticket,
                                result->compact_confirmable ? control::PendingStage::confirm
                                                            : control::PendingStage::think,
                                card->token);
            if (code != control::PendingCode::ok)
                return pending_failure(code);
            draft_->cancel_token.assign(back_token);
        }
        auto direct = result->confirmable && available;
        auto compact = result->compact_confirmable && available;
        return HumanAdvice{transfer::move(exchange).receipt.value(), direct, compact,
                           transfer::move(card), transfer::move(back_token)};
    }

  public:
    explicit Impl(HumanSessionOptions options) : options_(transfer::move(options)) {}
    bool configure_identity(std::string database, std::optional<std::string> fixture) {
        if (!on_owner() || phase_.state() != S::Fresh)
            return false;
        auto candidate = storage::try_owner<IdentitySource>();
        if (!candidate || !candidate->configure(transfer::move(database), transfer::move(fixture)))
            return false;
        if (!phase_.dispatch<E::Configure>())
            return false;
        lease::access::make_rw(identity_).assign(transfer::move(candidate));
        return true;
    }
    bool initialize_identity(bool cold, IdentityReceiptJoiner* joiner) {
        return on_owner() && phase_.state() == S::Prepared && identity_ &&
               identity_->initialize(cold, joiner) && phase_.dispatch<E::Initialize>();
    }
    bool configure_refresh(port::Owner<HumanModelRefreshSource> source) {
        if (!on_owner() || phase_.state() != S::Initialized || refresh_source_ || !source)
            return false;
        lease::access::make_rw(refresh_source_).assign(transfer::move(source));
        return true;
    }
    bool activate(std::uint64_t generation) {
        if (!on_owner() || phase_.state() != S::Initialized || !generation ||
            !options_.request_ms || !options_.compact_ms || !options_.fallback_output)
            return false;
        using K = control::RouteKind;
        std::array<control::Contribution, command_domains.size()> by_domain{};
        for (std::size_t i = 0; i < by_domain.size(); ++i)
            by_domain[i].owner.assign(command_domains[i]);
        for (auto declaration : human_commands) {
            if (!selected_command(declaration.command, options_))
                continue;
            auto slot = static_cast<std::uint64_t>(declaration.command);
            const auto domain = domain_index(declaration.domain);
            by_domain[domain].routes.push_back({K::command, std::string(declaration.name), slot});
            for (auto alias : declaration.aliases)
                if (!alias.empty())
                    by_domain[domain].routes.push_back({K::command, std::string(alias), slot});
        }
        // Built-in panel handling uses typed choices. Preserve the independent
        // legacy interaction namespace when adding replaceable plugin parsers.
        static constexpr std::pair<Command, std::string_view> builtins[] = {
            {Command::control, "control.panel.show"},
            {Command::control, "control.panel.back"},
            {Command::log, "control.log.open"},
            {Command::log, "control.log.start"},
            {Command::log, "control.log.end"},
            {Command::interrupt, "control.interrupt.run"},
            {Command::compact, "control.compact.run"},
            {Command::reset, "control.reset.open"},
            {Command::reset, "control.reset.confirm"},
            {Command::reset, "control.reset.cancel"},
            {Command::think, "control.think.open"},
            {Command::think, "control.think.set"},
            {Command::model, "control.model.open"},
            {Command::model, "control.model.confirm"},
            {Command::model, "control.model.think"},
            {Command::model, "control.model.cancel"},
            {Command::model, "control.model.set"}};
        for (auto entry : builtins) {
            auto slot = static_cast<std::size_t>(entry.first);
            by_domain[domain_index(command_slots[slot]->domain)].routes.push_back(
                {K::interaction, std::string(entry.second), slot});
        }
        std::vector<control::Contribution> contributions;
        std::vector<std::size_t> domains;
        for (std::size_t i = 0; i < by_domain.size(); ++i)
            if (!by_domain[i].routes.empty()) {
                domains.push_back(i);
                contributions.push_back(std::exchange(by_domain[i], {}));
            }
        auto mounted = routes_.install_batch(transfer::move(contributions));
        if (mounted.code != execution::GateCode::ok || mounted.mounts.size() != domains.size())
            return false;
        for (std::size_t i = 0; i < domains.size(); ++i)
            command_mounts_[domains[i]] = mounted.mounts[i].value;
        generation_ = generation;
        return phase_.dispatch<E::Activate>();
    }
    bool close() {
        if (!on_owner() || phase_.state() == S::Consuming)
            return false;
        if (phase_.state() == S::Closed)
            return true;
        if (identity_ && !identity_->close())
            return false;
        std::vector<control::MountNumber> mounted;
        for (auto mount : command_mounts_)
            if (mount)
                mounted.push_back({mount});
        for (auto group = plugin_commands_.begin(); group != plugin_commands_.end(); ++group)
            mounted.push_back({group->first});
        if (!mounted.empty()) {
            if (routes_.withdraw_batch(transfer::move(mounted)).code != execution::GateCode::ok)
                return false;
            command_mounts_.fill(0);
            plugin_commands_.clear();
        }
        auto retired = pending_.invalidate(true);
        if (retired.code != control::PendingCode::ok ||
            (draft_  ? retired.tokens != std::vector{draft_->token}
             : menu_ ? retired.tokens != std::vector{menu_->token}
                     : !retired.tokens.empty()))
            return false;
        draft_.reset();
        menu_.reset();
        scope_ = 0;
        generation_ = 0;
        identity_.reset();
        refresh_source_.reset();
        return resident_phase_.dispatch<RE::Close>() && phase_.dispatch<E::Close>();
    }
    ResidentSlot<ConfigurationPort, Impl> configuration_slot{this};
    ConfigurationReply memory_swap_status(memory::l3_inventory::SwapStatusQuery,
                                          IdentityReceiptJoiner*) {
        return ConfigurationUnavailable{};
    }
    ConfigurationReply configuration(ConfigurationQuery query, IdentityReceiptJoiner* joiner) {
        if (!on_owner())
            return ConfigurationUnavailable{};
        auto phase = phase_.state();
        if ((phase != S::Ready && phase != S::Consuming) || !generation_ || !controls_mounted() ||
            !identity_)
            return ConfigurationUnavailable{};
        switch (query) {
        case ConfigurationQuery::identity_inspect:
            return identity_->configuration(false, joiner);
        case ConfigurationQuery::identity_refresh:
            return identity_->configuration(true, joiner);
        case ConfigurationQuery::control_inspect:
            return routes_.status();
        case ConfigurationQuery::cache_inspect:
        case ConfigurationQuery::cache_configure:
        case ConfigurationQuery::plugins_inspect:
        case ConfigurationQuery::memory_inspect:
        case ConfigurationQuery::memory_refresh:
        case ConfigurationQuery::memory_swap_status:
        case ConfigurationQuery::memory_swap_cancel:
        case ConfigurationQuery::memory_swap_resume:
        case ConfigurationQuery::memory_attach:
        case ConfigurationQuery::memory_detach:
        case ConfigurationQuery::memory_swap_start:
        case ConfigurationQuery::memory_providers:
            return ConfigurationUnavailable{};
        }
        return ConfigurationUnavailable{};
    }
    ConfigurationStep begin_configuration(ConfigurationQuery query) {
        if (!on_owner() || (phase_.state() != S::Ready && phase_.state() != S::Consuming) ||
            !generation_ || !controls_mounted() || !identity_)
            return ConfigurationReply{ConfigurationUnavailable{}};
        if (query == ConfigurationQuery::control_inspect)
            return ConfigurationReply{routes_.status()};
        // Prompt capture for a mutable human control owns the same read lane.
        // Never let an unrelated refresh overtake its exact receipt.
        if (resident_phase_.state() == RS::Profile)
            return ConfigurationReply{
                identity::ReadFailure{persistence::Failure{persistence::Code::busy}}};
        return identity_->begin_configuration(query);
    }
    ConfigurationStep resume_configuration(ConfigurationReadWake wake) {
        if (!on_owner() || !identity_)
            return ConfigurationReply{ConfigurationUnavailable{}};
        return identity_->resume_configuration(wake);
    }
    ConfigurationReply cache_configuration(m::cache_configuration::Patch, DialogueJoiner*) {
        // The session's scoped join only services configuration while a human
        // operation is in flight. Never reenter the dialogue/control ticket.
        return m::cache_configuration::Receipt{{on_owner() && phase_.state() == S::Consuming
                                                    ? m::settings::Code::busy
                                                    : m::settings::Code::unavailable}};
    }
    struct PreparedText {
        DialogueTextRecipe recipe;
        prompt::EpochObservation epoch;
    };
    using PreparedTextResult = std::variant<PreparedText, HumanRefused, HumanFailed>;
    PreparedTextResult text_from_route(HumanControlEvidence exchange, EpochResult observed) {
        auto* route = receipt<m::HostCatalogueBindingReceipt>(&exchange);
        if (!route || route->code != m::HostCatalogCode::ok)
            return HumanFailed{HumanError::turn_prepare, transfer::move(exchange)};
        if (!route->binding)
            return HumanRefused{HumanRefusal::no_active_model, transfer::move(exchange)};
        if (std::holds_alternative<DialogueFault>(observed))
            return HumanFailed{HumanError::turn_prepare, transfer::move(exchange),
                               std::get<DialogueFault>(transfer::move(observed))};
        auto epoch = std::get<prompt::EpochObservation>(transfer::move(observed));
        auto binding = std::exchange(route->binding, {}).value();
        auto cold =
            epoch.cold() ? configured_authors(true) : std::vector<prompt::EpochContribution>{};
        return PreparedText{{{std::exchange(binding.endpoint, {}),
                              std::exchange(binding.digest, {}),
                              generation_,
                              policy(),
                              {},
                              false,
                              {}},
                             surface(false),
                             limits(),
                             transfer::move(cold),
                             configured_authors(false),
                             options_.request_ms,
                             options_.stream && route->supports_streaming,
                             options_.compact_ms,
                             identity_->archive_timezone(),
                             options_.review,
                             {},
                             false,
                             identity_->persisted()},
                            transfer::move(epoch)};
    }
    PreparedTextResult prepare_text(DialogueOwner* owner, DialogueJoiner* joiner, bool transient) {
        auto exchange = control(owner, joiner, m::HostCatalogueRouteQuery{generation_, {}, false});
        return text_from_route(transfer::move(exchange),
                               transient ? owner->side_epoch() : owner->epoch());
    }
    AutoProfileResult auto_profile(AutoProfileInput input) {
        if (!on_owner() || phase_.state() != S::Ready || !identity_)
            return DialogueFault{DialogueCode::busy};
        auto reply = std::holds_alternative<IdentityPromptRead>(input)
                         ? identity_->begin_prompt()
                         : identity_->resume_prompt(std::get<IdentityPromptWake>(input));
        if (auto* wait = std::get_if<IdentityPromptWait>(&reply))
            return *wait;
        if (std::holds_alternative<identity::PromptText>(reply)) {
            auto profile = std::get<identity::PromptText>(transfer::move(reply));
            if (identity_->persisted())
                return persisted_authors(transfer::move(profile));
            return IdentitySource::cold_authors(transfer::move(profile));
        }
        auto error = std::get<HumanIdentityEvidence>(transfer::move(reply));
        return error.transport && !error.transport->ok()
                   ? DialogueFault{DialogueCode::storage, *error.transport}
                   : DialogueFault{DialogueCode::prompt};
    }
    HumanTextRecipe prepare_text_recipe(DialogueOwner* owner, DialogueJoiner* joiner) {
        if (!on_owner() || phase_.state() != S::Ready || !generation_)
            return HumanFailed{HumanError::not_ready};
        auto value = prepare_text(owner, joiner, false);
        if (std::holds_alternative<HumanFailed>(value))
            return std::get<HumanFailed>(transfer::move(value));
        if (std::holds_alternative<HumanRefused>(value))
            return std::get<HumanRefused>(transfer::move(value));
        return std::get<PreparedText>(transfer::move(value)).recipe;
    }
    HumanReply run_text(DialogueOwner* owner, DialogueJoiner* joiner, std::string text,
                        std::string now, bool transient) {
        auto value = prepare_text(owner, joiner, transient);
        if (std::holds_alternative<HumanFailed>(value))
            return std::get<HumanFailed>(transfer::move(value));
        if (std::holds_alternative<HumanRefused>(value))
            return std::get<HumanRefused>(transfer::move(value));
        auto prepared = std::get<PreparedText>(transfer::move(value));
        auto epoch = std::exchange(prepared.epoch, {});
        HumanSideIngress recipe(transfer::move(prepared).recipe, scope_);
        auto opening = recipe.open(owner, transfer::move(epoch), transfer::move(text),
                                   transfer::move(now), transient);
        if (std::holds_alternative<HumanFailed>(opening))
            return std::get<HumanFailed>(transfer::move(opening));
        if (std::holds_alternative<HumanRefused>(opening))
            return std::get<HumanRefused>(transfer::move(opening));
        auto initial = std::get<DialogueStep>(transfer::move(opening));
        auto step = transient ? joiner->finish(owner, transfer::move(initial))
                              : recipe.finish(owner, joiner, transfer::move(initial));
        auto reply = human_text_result(transfer::move(step));
        if (auto* result = std::get_if<DialogueTurn>(&reply);
            result && result->response && result->memory_closed && result->checkpoint &&
            !result->failure && !result->cleanup && !result->persistence)
            identity_->retire_cold();
        return reply;
    }
    HumanResidentReply resident_finish(HumanReply result, DialogueRecipeChange change,
                                       std::optional<HumanReply> followup,
                                       std::optional<Fault> transport,
                                       std::optional<std::uint64_t> generation) {
        if (resident_phase_.state() != RS::Idle && !resident_phase_.dispatch<RE::Finish>())
            return {HumanFailed{HumanError::not_ready}, DropDialogueRecipe{}};
        if (!phase_.dispatch<E::Finish>())
            return {HumanFailed{HumanError::not_ready}, DropDialogueRecipe{}};
        return {transfer::move(result), transfer::move(change), transfer::move(followup),
                transfer::move(transport), generation};
    }
    HumanResidentReply resident_finish(HumanReply result) {
        return resident_finish(transfer::move(result), KeepDialogueRecipe{}, {}, {}, {});
    }

    HumanResidentReply resident_finish(HumanReply result, DialogueRecipeChange change) {
        return resident_finish(transfer::move(result), transfer::move(change), {}, {}, {});
    }

    HumanResidentReply resident_finish(HumanReply result, DialogueRecipeChange change,
                                       std::optional<HumanReply> followup) {
        return resident_finish(transfer::move(result), transfer::move(change),
                               transfer::move(followup), {}, {});
    }

    bool retire_resident_advice(std::uint64_t scope) {
        if (!on_owner() || phase_.state() != S::Ready || !scope)
            return false;
        if (discard_all() != control::PendingCode::ok)
            return false;
        scope_ = scope;
        return true;
    }
    bool abandon_resident_control() {
        return on_owner() && phase_.state() == S::Consuming &&
               resident_phase_.dispatch<RE::Finish>() && phase_.dispatch<E::Finish>();
    }
    HumanReply command_catalogue(bool public_panel) {
        auto snapshot = routes_.command_catalogue();
        if (snapshot.code != execution::GateCode::ok)
            return HumanFailed{HumanError::not_ready};
        HumanCommandCatalog catalog;
        catalog.commands.reserve(snapshot.rows.size());
        std::size_t admitted = 0;
        for (auto declaration : human_commands) {
            if (!selected_command(declaration.command, options_))
                continue;
            auto slot = static_cast<std::uint64_t>(declaration.command);
            auto mount = command_mounts_[domain_index(declaration.domain)];
            auto found = read_range::first(snapshot.rows.begin(), snapshot.rows.end(),
                                           [mount, slot](auto const* row) {
                                               return row->mount == mount && row->slot == slot;
                                           });
            if (found == snapshot.rows.end())
                return HumanFailed{HumanError::not_ready};
            auto* route = &*found;
            std::vector<std::string> aliases;
            for (auto alias : declaration.aliases)
                if (!alias.empty())
                    aliases.emplace_back(alias);
            auto kind = bound_command({execution::GateCode::ok, route->mount, route->slot});
            if (kind != declaration.command || route->name != declaration.name ||
                route->aliases != aliases)
                return HumanFailed{HumanError::not_ready};
            catalog.commands.push_back(
                {std::exchange(route->name, {}), std::string(declaration.usage),
                 std::string(declaration.description), declaration.public_menu});
            ++admitted;
        }
        for (auto route = snapshot.rows.cbegin(); route != snapshot.rows.cend(); ++route) {
            auto found = plugin_commands_.find(route->mount);
            if (found == plugin_commands_.end())
                continue;
            auto const* commands = &found->second.declarations;
            auto command =
                std::ranges::find(*commands, route->slot, &PluginCommandDeclaration::slot);
            if (command == commands->end() || command->info.name != route->name ||
                command->aliases != route->aliases)
                return HumanFailed{HumanError::not_ready};
            catalog.commands.push_back(command->info);
            ++admitted;
        }
        if (admitted != snapshot.rows.size())
            return HumanFailed{HumanError::not_ready};
        if (public_panel) {
            // Match the original module registration order. Keep plugin rows in
            // their published order and private TTY commands off physical panels.
            constexpr std::array order{
                Command::btw,           Command::status,  Command::interrupt,
                Command::log,           Command::compact, Command::reset,
                Command::think,         Command::model,   Command::refresh_model,
                Command::memory_review, Command::control, Command::cache_policy};
            auto hidden =
                std::ranges::remove(catalog.commands, false, &HumanCommandInfo::public_menu);
            catalog.commands.erase(hidden.begin(), hidden.end());
            auto next = catalog.commands.begin();
            for (auto kind : order) {
                auto found = std::ranges::find(next, catalog.commands.end(),
                                               command_slots[static_cast<std::size_t>(kind)]->name,
                                               &HumanCommandInfo::name);
                if (found == catalog.commands.end())
                    continue;
                std::rotate(next, found, found + 1);
                if (kind == Command::model)
                    next->usage.assign("/model [endpoint_id]");
                if (kind == Command::think)
                    next->usage.assign("/think [level]");
                if (kind == Command::reset || kind == Command::compact)
                    next->usage.assign("/" + next->name);
                ++next;
            }
        }
        return catalog;
    }
    std::optional<channel::CommandMenu> command_menu() {
        if (!on_owner() || !generation_ || phase_.state() != S::Ready)
            return {};
        auto observed = command_catalogue(true);
        auto* catalogue = std::get_if<HumanCommandCatalog>(&observed);
        if (!catalogue)
            return {};
        channel::CommandMenu result;
        result.entries.reserve(catalogue->commands.size());
        for (auto row = catalogue->commands.begin(); row != catalogue->commands.end(); ++row)
            if (row->public_menu) {
                auto description = control::trim(std::exchange(row->description, {}));
                if (!description.empty())
                    result.entries.push_back(
                        {std::exchange(row->name, {}), transfer::move(description)});
            }
        return result;
    }
    HumanPanelSelection select_panel(HumanMenuChoice input, std::uint64_t scope) {
        if (!on_owner() || phase_.state() != S::Ready || !generation_)
            return HumanFailed{HumanError::not_ready};
        if (input.kind != HumanMenuKind::panel)
            return HumanRefused{HumanRefusal::no_confirmation};
        auto identity = input.identity;
        auto selected = select_menu(transfer::move(input), scope);
        if (std::holds_alternative<HumanFailed>(selected))
            return std::get<HumanFailed>(transfer::move(selected));
        if (std::holds_alternative<HumanRefused>(selected))
            return std::get<HumanRefused>(transfer::move(selected));
        auto* action = std::get_if<MenuAction>(&selected);
        if (!action)
            return HumanFailed{HumanError::pending_control};
        if (auto* call = std::get_if<PluginCommandCall>(action)) {
            if (call->interaction_slot)
                call->interaction_id.assign(transfer::move(identity));
            if (!admits_plugin_command(*call))
                return HumanRefused{HumanRefusal::no_confirmation};
            return HumanControlPlan{
                HumanControlRoute::plugin, "/" + call->name,
                std::get<PluginCommandCall>(std::get<MenuAction>(transfer::move(selected)))};
        }
        auto* panel = std::get_if<PanelCommand>(action);
        if (!panel)
            return HumanFailed{HumanError::pending_control};
        auto declaration = command_slots[static_cast<std::size_t>(panel->command)];
        if (!declaration ||
            (declaration->panel_label.empty() && panel->command != Command::control))
            return HumanFailed{HumanError::catalogue_view};
        auto pin = routes_.resolve({control::RouteKind::command, std::string(declaration->name)});
        if (bound_command(pin) != panel->command)
            return HumanRefused{HumanRefusal::no_confirmation};
        control::CommandLexeme command{
            true, std::string(declaration->name), {}, "/" + std::string(declaration->name)};
        if (!panel->argument.empty()) {
            command.raw += " " + panel->argument;
            command.arguments.push_back(std::exchange(panel->argument, {}));
        }
        return command_plan(transfer::move(command), panel->command);
    }
    // Observe mounted declarations without consuming a draft or opening a second control transaction.
    HumanReply active_panel() {
        if (!on_owner() || !generation_ || !controls_mounted() ||
            (phase_.state() != S::Ready && phase_.state() != S::Consuming))
            return HumanFailed{HumanError::not_ready};
        return command_catalogue(true);
    }
    HumanControlPlan classify_control(std::string text) const {
        if (!on_owner() || !generation_ || !controls_mounted() ||
            (phase_.state() != S::Ready && phase_.state() != S::Consuming) ||
            !valid_human_text(text))
            return {HumanControlRoute::unavailable, {}};
        if (!control::slash_candidate(text, false))
            return {HumanControlRoute::ordinary, transfer::move(text)};
        auto command = control::lex_command(transfer::move(text));
        auto pin = routes_.resolve({control::RouteKind::command, command.name});
        if (pin.code == execution::GateCode::ok) {
            auto it = plugin_commands_.find(pin.mount);
            if (it != plugin_commands_.end()) {
                auto const* group = &it->second;
                auto item = std::ranges::find(group->declarations, pin.slot,
                                              &PluginCommandDeclaration::slot);
                if (item == group->declarations.end())
                    return {HumanControlRoute::unavailable, {}};
                return {HumanControlRoute::plugin, std::exchange(command.raw, {}),
                        PluginCommandCall{group->owner, item->info.name, pin.mount,
                                          group->binding_generation, pin.slot,
                                          std::exchange(command.arguments, {})}};
            }
        }
        auto kind = bound_command(pin);
        return command_plan(transfer::move(command), kind);
    }
    HumanResidentStep begin_resident_hot_compact(m::budget::PaidHotCompact permit) {
        // This fixed background operation is not a synthetic human slash command.
        // It cannot consume or replace a pending human confirmation.
        if (!on_owner() || !generation_ || phase_.state() != S::Ready || draft_ ||
            options_.cache_control != CacheControlMount::configured ||
            permit.key.anchor.catalogue != generation_ || permit.key.anchor.scope != "pal:resident")
            return HumanResidentReply{HumanFailed{HumanError::not_ready}};
        if (discard_menu() != control::PendingCode::ok || !phase_.dispatch<E::Consume>())
            return HumanResidentReply{HumanFailed{HumanError::not_ready}};
        auto id = identifier();
        auto now = dialogue_timestamp();
        if (!id || !now)
            return resident_finish(HumanFailed{HumanError::compact_prepare});
        DialogueCompactInput work{*transfer::move(id),
                                  *transfer::move(now),
                                  identity_->archive_timezone(),
                                  generation_,
                                  policy(),
                                  limits(),
                                  options_.compact_ms,
                                  {},
                                  options_.review,
                                  transfer::move(permit)};
        if (!resident_phase_.dispatch<RE::ProfileQuery>())
            return resident_finish(HumanFailed{HumanError::not_ready});
        return HumanResidentQuery{IdentityPromptRead{}, HumanProfileRead{transfer::move(work), {}}};
    }
    HumanResidentStep begin_resident_control(HumanLine line) {
        if (!on_owner() || !generation_ || phase_.state() != S::Ready ||
            !phase_.dispatch<E::Consume>())
            return HumanResidentReply{HumanFailed{HumanError::not_ready}};
        if (!line.scope || line.text.size() > 1024 * 1024 || !ir::valid_utf8(line.text) ||
            line.text.find('\0') != line.text.npos)
            return resident_finish(HumanFailed{HumanError::invalid_input});
        // A card selection has no authority to change the current human
        // scope or replace an existing draft. Match the issued card and its
        // one pending permit before entering the ordinary confirm route.
        std::optional<MenuAction> selected_menu;
        if (auto* choice = std::get_if<HumanMenuChoice>(&line.choice)) {
            if (!line.text.empty() ||
                !supports(line.capabilities, ChannelCapabilities::model_menu) ||
                choice->kind != HumanMenuKind::model)
                return resident_finish(HumanRefused{HumanRefusal::no_confirmation});
            auto selected =
                select_menu(std::get<HumanMenuChoice>(std::exchange(line.choice, {})), line.scope);
            if (std::holds_alternative<HumanRefused>(selected))
                return resident_finish(std::get<HumanRefused>(transfer::move(selected)));
            if (std::holds_alternative<HumanFailed>(selected))
                return resident_finish(std::get<HumanFailed>(transfer::move(selected)));
            selected_menu.emplace(std::get<MenuAction>(transfer::move(selected)));
        }
        if (auto* choice = std::get_if<HumanResetChoice>(&line.choice)) {
            if (!line.text.empty() ||
                !supports(line.capabilities, ChannelCapabilities::reset_confirmation) ||
                line.scope != scope_ || !draft_ || draft_->kind != DraftKind::reset ||
                draft_->request != choice->identity || choice->token.empty())
                return resident_finish(HumanRefused{HumanRefusal::no_confirmation});
            if (draft_->cancel_token == choice->token) {
                if (auto code = discard(DraftKind::reset); code != control::PendingCode::ok)
                    return resident_finish(pending_failure(code));
                if (!resident_phase_.dispatch<RE::DiscardReset>())
                    return resident_finish(HumanFailed{HumanError::not_ready});
                return HumanResidentQuery{ResetDiscardRequest{},
                                          HumanResetCleanup{HumanResetCancelled{}}};
            }
            if (draft_->choice_token != choice->token)
                return resident_finish(HumanRefused{HumanRefusal::no_confirmation});
            line.text.assign("/reset confirm " + draft_->request);
        }
        if (auto* choice = std::get_if<HumanModelChoice>(&line.choice)) {
            if (!line.text.empty() ||
                !supports(line.capabilities, ChannelCapabilities::model_confirmation) ||
                line.scope != scope_ || !draft_ || draft_->kind != DraftKind::selection ||
                draft_->request != choice->identity || choice->token.empty())
                return resident_finish(HumanRefused{HumanRefusal::no_confirmation});
            if (choice->token == draft_->choice_token)
                line.text.assign("/confirm");
            else if (supports(line.capabilities, ChannelCapabilities::model_menu) &&
                     choice->token == draft_->cancel_token) {
                // Retire the exact switch permit before requesting a new catalogue.
                if (auto code = discard(DraftKind::selection); code != control::PendingCode::ok)
                    return resident_finish(pending_failure(code));
                selected_menu.emplace(MenuBackToModels{});
            } else
                return resident_finish(HumanRefused{HumanRefusal::no_confirmation});
        }
        if (line.scope != scope_) {
            if (auto code = discard_all(); code != control::PendingCode::ok)
                return resident_finish(pending_failure(code));
            scope_ = line.scope;
        }
        auto now = dialogue_timestamp();
        if (!now)
            return resident_finish(HumanFailed{HumanError::timestamp});
        if (auto code = discard_menu(); code != control::PendingCode::ok)
            return resident_finish(pending_failure(code));
        std::optional<std::string> menu_effort_endpoint;
        if (selected_menu)
            if (auto* effort = std::get_if<MenuCurrentEffort>(&*selected_menu))
                menu_effort_endpoint.emplace(effort->endpoint);
        std::optional<std::string> active_menu_endpoint;
        if (selected_menu)
            if (auto* endpoint = std::get_if<MenuEndpoint>(&*selected_menu);
                endpoint && endpoint->active)
                active_menu_endpoint.emplace(endpoint->endpoint);
        auto command = selected_menu ? menu_command(*transfer::move(selected_menu))
                                     : control::lex_command(std::exchange(line.text, {}));
        auto pin = routes_.resolve({control::RouteKind::command, std::exchange(command.name, {})});
        auto kind = bound_command(pin);
        if (kind == Command::reset) {
            if (auto code = discard(DraftKind::selection); code != control::PendingCode::ok)
                return resident_finish(pending_failure(code));
            if (auto clear_personal = reset_offer_scope(&command.arguments)) {
                if (!resident_phase_.dispatch<RE::ResetOfferQuery>())
                    return resident_finish(HumanFailed{HumanError::not_ready});
                // A new human scope (or intervening command, or scope change between
                // /reset and /reset all) must never renew an old domain reset permit.
                bool fresh = !draft_ || draft_->kind != DraftKind::reset ||
                             draft_->clear_personal != *clear_personal;
                return HumanResidentQuery{ResetOfferRequest{fresh, *clear_personal},
                                          HumanResetOfferCompletion{}};
            }
            auto approved = reset_approval(std::exchange(command.arguments, {}));
            if (std::holds_alternative<HumanFailed>(approved))
                return resident_finish(std::get<HumanFailed>(transfer::move(approved)));
            if (std::holds_alternative<HumanRefused>(approved))
                return resident_finish(std::get<HumanRefused>(transfer::move(approved)));
            if (!resident_phase_.dispatch<RE::ProfileQuery>())
                return resident_finish(HumanFailed{HumanError::not_ready});
            return HumanResidentQuery{
                IdentityPromptRead{},
                HumanProfileRead{std::get<DialogueResetInput>(transfer::move(approved)), {}}};
        }
        if (auto code = discard(DraftKind::reset); code != control::PendingCode::ok)
            return resident_finish(pending_failure(code));
        if (kind == Command::confirm && command.arguments.empty()) {
            auto facts = accept_selection();
            if (facts.code == control::PendingCode::missing)
                return resident_finish(HumanRefused{HumanRefusal::no_confirmation});
            if (facts.code != control::PendingCode::ok)
                return resident_finish(pending_failure(facts.code));
            DialogueConfirmSelection confirmed{draft_->ticket, transfer::move(now).value()};
            if (facts.stage == control::PendingStage::confirm) {
                auto id = identifier();
                if (!id)
                    return resident_finish(HumanFailed{HumanError::handoff_prepare});
                confirmed.handoff.emplace(DialogueHandoffOptions{*transfer::move(id),
                                                                 identity_->archive_timezone(),
                                                                 options_.compact_ms,
                                                                 {},
                                                                 options_.review});
                if (!resident_phase_.dispatch<RE::ProfileQuery>())
                    return resident_finish(HumanFailed{HumanError::not_ready});
                // The producer starts only after the effect port reserves the
                // entire control. The exact human permit survives this read.
                return HumanResidentQuery{IdentityPromptRead{},
                                          HumanProfileRead{transfer::move(confirmed), {}}};
            }
            if (auto code = consume_draft(DraftKind::selection); code != control::PendingCode::ok)
                return resident_finish(pending_failure(code));
            if (!resident_phase_.dispatch<RE::ConfirmQuery>())
                return resident_finish(HumanFailed{HumanError::not_ready});
            return HumanResidentQuery{transfer::move(confirmed), HumanSwitchConfirm{}};
        }
        if (auto code = discard_all(); code != control::PendingCode::ok)
            return resident_finish(pending_failure(code));
        auto args = std::exchange(command.arguments, {});
        if (kind == Command::control && args.empty()) {
            auto reply =
                command_catalogue(supports(line.capabilities, ChannelCapabilities::control_panel));
            if (!supports(line.capabilities, ChannelCapabilities::control_panel))
                return resident_finish(transfer::move(reply));
            return MenuReply{transfer::move(reply)}.panel(this);
        }
        if (kind == Command::log) {
            if (auto request = log_request(transfer::move(args))) {
                if (request->setting ||
                    !supports(line.capabilities, ChannelCapabilities::control_panel))
                    return resident_finish(*request);
                auto card = publish_choices(HumanMenuKind::panel,
                                            {{"Start logging", PanelCommand{Command::log, "start"}},
                                             {"Stop logging", PanelCommand{Command::log, "end"}},
                                             {"Back", PanelCommand{Command::control}}});
                return MenuReply{*request}.finish(this, transfer::move(card));
            }
            return resident_finish(HumanRefused{HumanRefusal::log_usage});
        }
        if ((kind == Command::model && args.size() == 1 && args[0] == "refresh") ||
            (kind == Command::refresh_model && args.empty())) {
            if (!refresh_source_)
                return resident_finish(
                    HumanRefreshSourceRefused{HumanRefreshSourceError::unavailable});
            if (!resident_phase_.dispatch<RE::RefreshQuery>())
                return resident_finish(HumanFailed{HumanError::not_ready});
            return HumanResidentQuery{
                RefreshSourceReadRequest{
                    lease::access::make_ro<lease::access::shared>(std::as_const(*refresh_source_))},
                HumanRefreshReadCompletion{}};
        }
        if (kind == Command::compact && args.size() <= 1) {
            auto id = identifier();
            if (!id)
                return resident_finish(HumanFailed{HumanError::compact_prepare});
            auto timezone =
                args.empty() ? identity_->archive_timezone() : std::exchange(args[0], {});
            auto work = DialogueCompactInput{*transfer::move(id),
                                             transfer::move(now).value(),
                                             transfer::move(timezone),
                                             generation_,
                                             policy(),
                                             limits(),
                                             options_.compact_ms,
                                             {},
                                             options_.review};
            if (!resident_phase_.dispatch<RE::ProfileQuery>())
                return resident_finish(HumanFailed{HumanError::not_ready});
            return HumanResidentQuery{IdentityPromptRead{},
                                      HumanProfileRead{transfer::move(work), {}}};
        }
        std::optional<HumanCatalogueOperation> work;
        if (kind == Command::cache_policy) {
            auto policy = human_cache_policy(transfer::move(args), transfer::move(now).value());
            if (policy)
                work.emplace(transfer::move(policy).value());
            if (!work)
                return resident_finish(HumanRefused{HumanRefusal::cache_policy_usage});
        } else if (kind == Command::model && args.empty())
            work.emplace(human_catalogue_view(generation_));
        else if (kind == Command::model && args.size() == 1 && args[0] != "refresh")
            work.emplace(human_target_effort(generation_, std::exchange(args[0], {}),
                                             transfer::move(now).value()));
        else if (kind == Command::think && args.empty())
            work.emplace(human_current_effort(generation_, transfer::move(now).value()));
        else if (kind == Command::think && args.size() == 1)
            work.emplace(
                human_commit_effort(generation_, std::exchange(args[0], {}), *transfer::move(now)));
        else if (kind == Command::model && args.size() == 2) {
            if (!resident_phase_.dispatch<RE::SwitchQuery>())
                return resident_finish(HumanFailed{HumanError::not_ready});
            auto endpoint = args[0];
            return HumanResidentQuery{
                m::HostCatalogueRouteQuery{generation_, std::exchange(args[0], {}), false},
                HumanSwitchRoute{transfer::move(endpoint), std::exchange(args[1], {}),
                                 supports(line.capabilities, ChannelCapabilities::model_menu)}};
        }
        if (work) {
            work->expected.model_menu =
                kind == Command::cache_policy
                    ? supports(line.capabilities, ChannelCapabilities::control_panel)
                    : supports(line.capabilities, ChannelCapabilities::model_menu);
            if (active_menu_endpoint)
                work->expected.endpoint.assign(*transfer::move(active_menu_endpoint));
            if (menu_effort_endpoint)
                if (auto* effort = std::get_if<m::HostCatalogueEffortCommit>(&work->input))
                    effort->endpoint.emplace(transfer::move(menu_effort_endpoint).value());
            if (!resident_phase_.dispatch<RE::CatalogueQuery>())
                return resident_finish(HumanFailed{HumanError::not_ready});
            return HumanResidentQuery{std::exchange(work->input, {}),
                                      std::exchange(work->expected, {})};
        }
        return resident_finish(HumanRefused{HumanRefusal::unknown_command});
    }
    HumanResidentStep resume_resident_control(HumanResidentContinuation continuation,
                                              CatalogueControlResult result,
                                              DialogueEpochResult observed) {
        if (!on_owner() || phase_.state() != S::Consuming)
            return HumanResidentReply{HumanFailed{HumanError::not_ready}, DropDialogueRecipe{}};
        auto expected = transfer::inspect(&continuation, [](auto const* value) {
            using T = std::decay_t<decltype(*value)>;
            if constexpr (std::is_same_v<T, HumanCatalogueExpectation>)
                return RS::Catalogue;
            else if constexpr (std::is_same_v<T, HumanSwitchRoute>)
                return RS::TargetRoute;
            else if constexpr (std::is_same_v<T, HumanSwitchAdvice>)
                return RS::Advice;
            else if constexpr (std::is_same_v<T, HumanProfileRead>)
                return RS::Profile;
            else if constexpr (std::is_same_v<T, HumanSwitchConfirm>)
                return RS::Confirm;
            else if constexpr (std::is_same_v<T, HumanCompactCompletion>)
                return RS::Compact;
            else if constexpr (std::is_same_v<T, HumanResetOfferCompletion>)
                return RS::ResetOffer;
            else if constexpr (std::is_same_v<T, HumanResetCompletion>)
                return RS::Reset;
            else if constexpr (std::is_same_v<T, HumanResetCleanup>)
                return RS::ResetCleanup;
            else if constexpr (std::is_same_v<T, HumanRefreshReadCompletion>)
                return RS::RefreshSource;
            else if constexpr (std::is_same_v<T, HumanRefreshCommitCompletion>)
                return RS::RefreshCommit;
            else
                return RS::Rebind;
        });
        if (resident_phase_.state() != expected)
            return resident_finish(HumanFailed{HumanError::not_ready}, DropDialogueRecipe{});
        if (std::holds_alternative<HumanRefreshReadCompletion>(continuation)) {
            if (std::holds_alternative<Fault>(result))
                return resident_finish(
                    HumanRefreshSourceRefused{HumanRefreshSourceError::unavailable},
                    KeepDialogueRecipe{}, {}, std::get<Fault>(transfer::move(result)), {});
            auto* source = std::get_if<RefreshSourceObserved>(&result);
            if (!source)
                return resident_finish(HumanFailed{HumanError::refresh_wait});
            if (auto* refused = std::get_if<HumanRefreshSourceError>(&source->value))
                return resident_finish(HumanRefreshSourceRefused{*refused});
            if (!resident_phase_.dispatch<RE::RefreshSourceRead>())
                return resident_finish(HumanFailed{HumanError::not_ready});
            return HumanResidentQuery{
                DialogueCatalogueRefreshRequest{
                    {generation_,
                     std::get<m::HostEndpointPolicyQuery>(
                         std::get<RefreshSourceObserved>(transfer::move(result)).value)}},
                HumanRefreshCommitCompletion{}};
        }
        if (std::holds_alternative<HumanResetOfferCompletion>(continuation)) {
            auto* offered = std::get_if<ResetOfferObserved>(&result);
            if (!offered)
                return resident_finish(HumanFailed{HumanError::reset_prepare});
            auto presented =
                reset_offer_result(std::get<ResetOfferObserved>(transfer::move(result)).value);
            if (!presented.discard)
                return resident_finish(transfer::move(presented).reply);
            if (!resident_phase_.dispatch<RE::DiscardReset>())
                return resident_finish(HumanFailed{HumanError::not_ready});
            return HumanResidentQuery{ResetDiscardRequest{},
                                      HumanResetCleanup{transfer::move(presented).reply}};
        }
        if (std::holds_alternative<HumanResetCleanup>(continuation)) {
            if (!std::holds_alternative<ResetDiscarded>(result))
                return resident_finish(HumanFailed{HumanError::reset_prepare});
            auto cleared = std::get<ResetDiscarded>(transfer::move(result));
            auto reply = std::get<HumanResetCleanup>(transfer::move(continuation)).reply;
            if (!cleared.failure)
                return resident_finish(transfer::move(reply));
            auto failure =
                HumanFailed{HumanError::reset_prepare, {}, transfer::move(cleared).failure};
            if (std::holds_alternative<HumanResetCancelled>(reply))
                return resident_finish(transfer::move(failure));
            return resident_finish(transfer::move(reply), KeepDialogueRecipe{},
                                   transfer::move(failure));
        }
        if (std::holds_alternative<HumanProfileRead>(continuation)) {
            auto profile = std::get<HumanProfileRead>(transfer::move(continuation));
            auto resume = [this, waiting = profile.waiting, input = transfer::move(result)]() {
                if (waiting) {
                    if (auto* wake = std::get_if<IdentityPromptWake>(&input);
                        wake && *waiting == wake->wait)
                        return identity_->resume_prompt(*wake);
                    // A mismatched wake may not claim the receipt. Join the actual
                    // admitted read as an explicit watch failure before retiring it.
                    return identity_->resume_prompt({*waiting, UV_EINVAL});
                }
                if (std::holds_alternative<IdentityPromptRead>(input))
                    return identity_->begin_prompt();
                return decltype(identity_->begin_prompt()){
                    HumanIdentityEvidence{persistence::Failure{persistence::Code::stale}}};
            };
            auto value = resume();
            if (auto* wait = std::get_if<IdentityPromptWait>(&value)) {
                profile.waiting.emplace(*wait);
                return HumanResidentQuery{*wait, transfer::move(profile)};
            }
            auto* confirmation = std::get_if<DialogueConfirmSelection>(&profile.operation);
            auto* reset = std::get_if<DialogueResetInput>(&profile.operation);
            if (std::holds_alternative<HumanIdentityEvidence>(value)) {
                if (confirmation)
                    if (auto code = discard(DraftKind::selection); code != control::PendingCode::ok)
                        return resident_finish(pending_failure(code));
                auto refused = HumanRefused{HumanRefusal::identity_profile,
                                            {},
                                            std::get<HumanIdentityEvidence>(transfer::move(value))};
                if (reset) {
                    if (!resident_phase_.dispatch<RE::DiscardReset>())
                        return resident_finish(HumanFailed{HumanError::not_ready});
                    return HumanResidentQuery{ResetDiscardRequest{},
                                              HumanResetCleanup{transfer::move(refused)}};
                }
                return resident_finish(transfer::move(refused));
            }
            if (reset) {
                if (!resident_phase_.dispatch<RE::ProfileReset>())
                    return resident_finish(HumanFailed{HumanError::not_ready});
                return HumanResidentQuery{
                    std::get<DialogueResetInput>(transfer::move(profile).operation),
                    HumanResetCompletion{std::get<identity::PromptText>(transfer::move(value))}};
            }
            std::optional<std::vector<prompt::EpochContribution>> next_authors;
            if (identity_->persisted())
                next_authors.emplace(
                    persisted_authors(std::get<identity::PromptText>(transfer::move(value))));
            if (confirmation) {
                if (!confirmation->handoff || !draft_ || draft_->ticket != confirmation->advice)
                    return resident_finish(HumanFailed{HumanError::handoff_prepare});
                if (next_authors)
                    confirmation->handoff->next_authors.emplace(
                        transfer::move(next_authors).value());
                else
                    confirmation->handoff->next_authors.reset();
                if (auto code = consume_draft(DraftKind::selection);
                    code != control::PendingCode::ok)
                    return resident_finish(pending_failure(code));
                if (!resident_phase_.dispatch<RE::ProfileConfirm>())
                    return resident_finish(HumanFailed{HumanError::not_ready});
                return HumanResidentQuery{
                    std::get<DialogueConfirmSelection>(transfer::move(profile).operation),
                    HumanSwitchConfirm{}};
            }
            const bool hot_cancelled = profile.hot_cancelled;
            auto compact = std::get<DialogueCompactInput>(transfer::move(profile).operation);
            if (hot_cancelled && compact.hot_compact) {
                // The identity read is physically joined before acknowledging
                // cancellation; no Compact operation has been admitted.
                DialogueCompactReport report;
                report.run.assign(std::exchange(compact.run, {}));
                report.ready = true;
                report.cancelled = true;
                return resident_finish(transfer::move(report));
            }
            if (next_authors)
                compact.next_authors.emplace(transfer::move(next_authors).value());
            else
                compact.next_authors.reset();
            if (!resident_phase_.dispatch<RE::ProfileCompact>())
                return resident_finish(HumanFailed{HumanError::not_ready});
            return HumanResidentQuery{transfer::move(compact), HumanCompactCompletion{}};
        }
        if (std::holds_alternative<Fault>(result)) {
            bool selection = std::holds_alternative<HumanSwitchConfirm>(continuation);
            bool compaction = std::holds_alternative<HumanCompactCompletion>(continuation);
            bool reset = std::holds_alternative<HumanResetCompletion>(continuation);
            bool refresh = std::holds_alternative<HumanRefreshCommitCompletion>(continuation);
            if (std::holds_alternative<HumanRecipeRebind>(continuation)) {
                auto rebind = std::get<HumanRecipeRebind>(transfer::move(continuation));
                auto generation = rebind.catalogue_generation;
                return resident_finish(transfer::move(rebind).outcome, DropDialogueRecipe{},
                                       HumanFailed{HumanError::turn_prepare},
                                       std::get<Fault>(transfer::move(result)), generation);
            }
            auto stage = selection    ? HumanError::selection_wait
                         : compaction ? HumanError::compact_wait
                         : reset      ? HumanError::reset_wait
                         : refresh    ? HumanError::refresh_wait
                                      : HumanError::catalogue_view;
            return resident_finish(HumanFailed{stage},
                                   selection || compaction || reset || refresh
                                       ? DialogueRecipeChange{DropDialogueRecipe{}}
                                       : DialogueRecipeChange{KeepDialogueRecipe{}},
                                   {}, std::get<Fault>(transfer::move(result)), {});
        }
        if (std::holds_alternative<HumanResetCompletion>(continuation))
            if (std::holds_alternative<ResetAdmissionRefused>(result))
                return resident_finish(HumanResetRefused{
                    std::get<ResetAdmissionRefused>(transfer::move(result)).failure});
        if (!std::holds_alternative<DialogueStep>(result))
            return resident_finish(HumanFailed{HumanError::not_ready}, DropDialogueRecipe{});
        auto step = std::get<DialogueStep>(transfer::move(result));
        if (std::holds_alternative<HumanRefreshCommitCompletion>(continuation)) {
            auto previous = generation_;
            auto outcome = refresh_result(evidence(transfer::move(step)));
            std::optional<std::uint64_t> published;
            if (generation_ != previous)
                published.emplace(generation_);
            auto* observed = std::get_if<m::HostCatalogueRefreshReceipt>(&outcome);
            if (!observed)
                return resident_finish(transfer::move(outcome), DropDialogueRecipe{});
            if (!observed->ready) {
                return resident_finish(transfer::move(outcome),
                                       UnresolvedDialogueRecipe{DialogueCode::settings_unobserved},
                                       {}, {}, published);
            }
            if (!observed->published)
                return resident_finish(transfer::move(outcome));
            if (!published || !observed->selection ||
                observed->code != m::HostCatalogueRefreshCode::ok)
                return resident_finish(transfer::move(outcome),
                                       UnresolvedDialogueRecipe{DialogueCode::invariant}, {}, {},
                                       published);
            std::optional<std::string> endpoint;
            if (observed->selection->active)
                endpoint.emplace(*observed->selection->active);
            bool absent = !endpoint;
            if (!resident_phase_.dispatch<RE::RefreshCommitted>())
                return resident_finish(transfer::move(outcome),
                                       UnresolvedDialogueRecipe{DialogueCode::invariant}, {}, {},
                                       published);
            return HumanResidentQuery{m::HostCatalogueRouteQuery{generation_, {}, false},
                                      HumanRecipeRebind{transfer::move(outcome),
                                                        transfer::move(endpoint), absent, absent,
                                                        published}};
        }
        if (std::holds_alternative<HumanResetCompletion>(continuation)) {
            auto outcome =
                reset_result(transfer::move(step),
                             std::get<HumanResetCompletion>(transfer::move(continuation)).profile);
            if (auto* report = std::get_if<DialogueResetReport>(&outcome);
                report && report->ready && (report->published || report->already_empty)) {
                if (!resident_phase_.dispatch<RE::ResetCommitted>())
                    return resident_finish(transfer::move(outcome), DropDialogueRecipe{},
                                           HumanFailed{HumanError::turn_prepare});
                return HumanResidentQuery{m::HostCatalogueRouteQuery{generation_, {}, false},
                                          HumanRecipeRebind{transfer::move(outcome), {}, true}};
            }
            // A joined reset report with no ready graph is a real recovery
            // obligation, including a durable commit with failed reconciliation.
            // Preserve it separately from physical shutdown.
            if (auto* report = std::get_if<DialogueResetReport>(&outcome);
                report && !report->ready) {
                auto code = report->failure ? report->failure->code : DialogueCode::storage;
                return resident_finish(transfer::move(outcome), UnresolvedDialogueRecipe{code});
            }
            return resident_finish(transfer::move(outcome), DropDialogueRecipe{});
        }
        if (auto* expectation = std::get_if<HumanCatalogueExpectation>(&continuation)) {
            auto command = expectation->command;
            bool interactive = expectation->model_menu;
            bool from_models =
                command == HumanCatalogueCommand::current_effort && !expectation->endpoint.empty();
            auto reply = human_catalogue_reply(
                std::get<HumanCatalogueExpectation>(transfer::move(continuation)),
                transfer::move(step));
            if (interactive)
                return MenuReply{transfer::move(reply)}.catalogue(this, command, from_models);
            return resident_finish(transfer::move(reply));
        }
        if (auto* target = std::get_if<HumanSwitchRoute>(&continuation)) {
            auto prepared = switch_payload(
                std::exchange(target->endpoint, {}), std::exchange(target->level, {}),
                evidence(transfer::move(step)), transfer::move(observed));
            if (std::holds_alternative<HumanFailed>(prepared))
                return resident_finish(std::get<HumanFailed>(transfer::move(prepared)));
            if (std::holds_alternative<HumanRefused>(prepared))
                return resident_finish(std::get<HumanRefused>(transfer::move(prepared)));
            if (!resident_phase_.dispatch<RE::RouteBound>())
                return resident_finish(HumanFailed{HumanError::not_ready});
            return HumanResidentQuery{std::get<DialogueSwitchRequest>(transfer::move(prepared)),
                                      HumanSwitchAdvice{target->model_menu}};
        }
        if (auto* advice = std::get_if<HumanSwitchAdvice>(&continuation))
            return resident_finish(
                switch_result(evidence(transfer::move(step)), advice->model_menu));
        if (std::holds_alternative<HumanCompactCompletion>(continuation)) {
            auto outcome = compact_result(transfer::move(step));
            if (auto* report = std::get_if<DialogueCompactReport>(&outcome)) {
                if (compact_complete(report)) {
                    if (!resident_phase_.dispatch<RE::CompactCommitted>())
                        return resident_finish(transfer::move(outcome), DropDialogueRecipe{},
                                               HumanFailed{HumanError::turn_prepare});
                    return HumanResidentQuery{m::HostCatalogueRouteQuery{generation_, {}, false},
                                              HumanRecipeRebind{transfer::move(outcome), {}}};
                }
                // If the owner reports a healthy, uninstalled candidate the
                // original epoch and recipe remain authoritative.
                bool preserve = report->ready && !report->installed && !report->cleanup;
                return resident_finish(transfer::move(outcome),
                                       preserve ? DialogueRecipeChange{KeepDialogueRecipe{}}
                                                : DialogueRecipeChange{DropDialogueRecipe{}});
            }
            bool refused = std::holds_alternative<HumanCompactRefused>(outcome);
            return resident_finish(transfer::move(outcome),
                                   refused ? DialogueRecipeChange{KeepDialogueRecipe{}}
                                           : DialogueRecipeChange{DropDialogueRecipe{}});
        }
        if (std::holds_alternative<HumanSwitchConfirm>(continuation)) {
            auto selected = selection_result(transfer::move(step));
            bool committed = std::holds_alternative<m::HostSelectionReceipt>(selected);
            if (auto* handoff = std::get_if<DialogueHandoffReport>(&selected))
                committed = handoff->ready && !handoff->failure && handoff->selection &&
                            handoff->selection->settings_committed &&
                            handoff->selection->published && handoff->selection->setting.view;
            if (committed) {
                if (!resident_phase_.dispatch<RE::SelectionCommitted>())
                    return resident_finish(transfer::move(selected), DropDialogueRecipe{},
                                           HumanFailed{HumanError::turn_prepare});
                auto* receipt = std::get_if<m::HostSelectionReceipt>(&selected);
                if (!receipt)
                    receipt = &*std::get<DialogueHandoffReport>(selected).selection;
                std::optional<std::string> endpoint;
                if (receipt->setting.view->active)
                    endpoint.emplace(*receipt->setting.view->active);
                return HumanResidentQuery{
                    m::HostCatalogueRouteQuery{generation_, {}, false},
                    HumanRecipeRebind{transfer::move(selected), transfer::move(endpoint)}};
            }
            // A failed portable handoff can still have committed its compact
            // epoch before selection was refused. Rebind that actual epoch,
            // without pretending the target selection succeeded.
            if (auto* handoff = std::get_if<DialogueHandoffReport>(&selected);
                handoff && handoff->ready) {
                bool selection_not_applied =
                    !handoff->selection ||
                    (!handoff->selection->settings_committed && !handoff->selection->published &&
                     handoff->selection->setting.storage.extent ==
                         m::settings::Extent::not_applied);
                if (selection_not_applied) {
                    if (handoff->compact && compact_complete(&*handoff->compact)) {
                        if (!resident_phase_.dispatch<RE::CompactCommitted>())
                            return resident_finish(transfer::move(selected), DropDialogueRecipe{},
                                                   HumanFailed{HumanError::turn_prepare});
                        return HumanResidentQuery{
                            m::HostCatalogueRouteQuery{generation_, {}, false},
                            HumanRecipeRebind{transfer::move(selected), {}}};
                    }
                    if (!handoff->compact ||
                        (handoff->compact->ready && !handoff->compact->installed &&
                         !handoff->compact->cleanup))
                        return resident_finish(transfer::move(selected));
                }
            }
            // A real known-not-applied direct selection refusal leaves the old
            // recipe authoritative. Uncertain or partially published controls
            // cannot reuse that recipe.
            auto change = DialogueRecipeChange{DropDialogueRecipe{}};
            if (auto* failed = std::get_if<HumanFailed>(&selected);
                failed && failed->control.receipt) {
                auto* returned =
                    std::get_if<m::HostSelectionReceipt>(&failed->control.receipt->value);
                if (returned && !returned->settings_committed && !returned->published &&
                    returned->setting.storage.extent == m::settings::Extent::not_applied)
                    change.emplace<KeepDialogueRecipe>();
            }
            return resident_finish(transfer::move(selected), transfer::move(change));
        }
        auto rebind = std::get<HumanRecipeRebind>(transfer::move(continuation));
        const auto published = rebind.catalogue_generation;
        auto prepared = text_from_route(evidence(transfer::move(step)), transfer::move(observed));
        if (std::holds_alternative<HumanFailed>(prepared))
            return resident_finish(transfer::move(rebind).outcome, DropDialogueRecipe{},
                                   std::get<HumanFailed>(transfer::move(prepared)), {}, published);
        if (auto* refused = std::get_if<HumanRefused>(&prepared)) {
            if (rebind.allow_absent && refused->reason == HumanRefusal::no_active_model)
                return resident_finish(transfer::move(rebind).outcome, NoSelectedDialogueRecipe{},
                                       {}, {}, published);
            return resident_finish(transfer::move(rebind).outcome, DropDialogueRecipe{},
                                   std::get<HumanRefused>(transfer::move(prepared)), {}, published);
        }
        auto recipe = std::get<PreparedText>(transfer::move(prepared)).recipe;
        if (rebind.require_absent ||
            (rebind.expected_endpoint && rebind.expected_endpoint != recipe.policy.endpoint))
            return resident_finish(transfer::move(rebind).outcome, DropDialogueRecipe{},
                                   HumanFailed{HumanError::turn_prepare}, {}, published);
        return resident_finish(transfer::move(rebind).outcome, transfer::move(recipe), {}, {},
                               published);
    }
    std::uint64_t generation() const noexcept {
        return on_owner() ? generation_ : 0;
    }
    bool consuming() const noexcept {
        return on_owner() && phase_.state() == S::Consuming;
    }
    struct JoinedCommand {
        ConfigurationJoiner joiner;
        HumanReply run(Impl* session, DialogueOwner* owner, HumanLine input) {
            auto result = session->dispatch(owner, &joiner.port, transfer::move(input));
            if (!session->phase_.dispatch<E::Finish>())
                std::terminate();
            return result;
        }
    };
    HumanReply consume(DialogueOwner* owner, DialogueJoiner* joiner, HumanLine input,
                       ConfigurationPort* configuration) {
        if (!on_owner() || !generation_ || phase_.state() != S::Ready ||
            !phase_.dispatch<E::Consume>())
            return HumanFailed{HumanError::not_ready};
        return JoinedCommand{{joiner, configuration}}.run(this, owner, transfer::move(input));
    }

  private:
    HumanReply dispatch(DialogueOwner* owner, DialogueJoiner* joiner, HumanLine input) {
        if (!input.scope || !std::holds_alternative<std::monostate>(input.choice))
            return HumanFailed{HumanError::invalid_input};
        // A pending confirmation belongs to one admitted human scope.
        // Changing scope retires it before any command is classified.
        // Do not forward scope to the History or Model owner.
        if (input.scope != scope_) {
            if (auto code = discard_all(); code != control::PendingCode::ok)
                return pending_failure(code);
            if (scope_)
                if (auto cleanup = clear_reset(owner))
                    return HumanFailed{HumanError::reset_prepare, {}, transfer::move(cleanup)};
            scope_ = input.scope;
        }
        if (input.text.size() > 1024 * 1024 || !ir::valid_utf8(input.text) ||
            input.text.find('\0') != input.text.npos) {
            if (auto code = discard_all(); code != control::PendingCode::ok)
                return pending_failure(code);
            if (auto cleanup = clear_reset(owner))
                return HumanFailed{HumanError::reset_prepare, {}, transfer::move(cleanup)};
            return HumanFailed{HumanError::invalid_input};
        }
        if (input.text.empty())
            return HumanEmpty{};
        auto now = dialogue_timestamp();
        if (!now)
            return HumanFailed{HumanError::timestamp};
        if (control::slash_candidate(input.text, false)) {
            auto command = control::lex_command(std::exchange(input.text, {}));
            auto args = std::exchange(command.arguments, {});
            auto pin =
                routes_.resolve({control::RouteKind::command, std::exchange(command.name, {})});
            auto selected = bound_command(pin);
            if (!selected) {
                if (auto code = discard_all(); code != control::PendingCode::ok)
                    return pending_failure(code);
                if (auto cleanup = clear_reset(owner))
                    return HumanFailed{HumanError::reset_prepare, {}, transfer::move(cleanup)};
                return HumanRefused{HumanRefusal::unknown_command};
            }
            auto kind = *selected;
            if (kind == Command::reset)
                return reset_control(owner, joiner, transfer::move(args));
            if (auto code = discard(DraftKind::reset); code != control::PendingCode::ok)
                return pending_failure(code);
            if (auto cleanup = clear_reset(owner))
                return HumanFailed{HumanError::reset_prepare, {}, transfer::move(cleanup)};
            if (kind == Command::confirm && args.empty())
                return confirm(owner, joiner, transfer::move(now).value());
            if (auto code = discard(DraftKind::selection); code != control::PendingCode::ok)
                return pending_failure(code);
            switch (kind) {
            case Command::btw: {
                if (auto text = side_question(transfer::move(command).raw))
                    return run_text(owner, joiner, *transfer::move(text),
                                    transfer::move(now).value(), true);
                break;
            }
            case Command::log:
                if (auto request = log_request(transfer::move(args))) {
                    if (auto enabled = owner->prompt_log(request->setting))
                        return HumanLogState{*enabled};
                    return HumanFailed{HumanError::not_ready};
                }
                return HumanRefused{HumanRefusal::log_usage};
            case Command::control:
                if (args.empty()) {
                    return command_catalogue(false);
                }
                break;
            case Command::status:
                if (args.empty()) {
                    auto result = owner->status();
                    if (std::holds_alternative<DialogueFault>(result))
                        return HumanFailed{HumanError::status,
                                           {},
                                           std::get<DialogueFault>(transfer::move(result))};
                    return std::get<DialogueStatus>(transfer::move(result));
                }
                break;
            case Command::interrupt:
                if (args.empty())
                    return HumanInterruptIdle{};
                break;
            case Command::quit:
                if (args.empty())
                    return HumanQuit{};
                break;
            case Command::compact:
                if (args.size() <= 1)
                    return compact(owner, joiner, transfer::move(now).value(),
                                   args.empty() ? identity_->archive_timezone()
                                                : std::exchange(args[0], {}));
                break;
            case Command::cache_policy:
                if (auto work =
                        human_cache_policy(transfer::move(args), transfer::move(now).value()))
                    return catalogue_exchange(owner, joiner, *transfer::move(work));
                return HumanRefused{HumanRefusal::cache_policy_usage};
            case Command::think:
                if (args.size() <= 1)
                    return think(owner, joiner, transfer::move(now).value(), transfer::move(args));
                break;
            case Command::model:
                if (args.size() == 1 && args.front() == "refresh")
                    return refresh_models(owner, joiner);
                if (args.size() <= 2)
                    return model_control(owner, joiner, transfer::move(now).value(),
                                         transfer::move(args));
                break;
            case Command::refresh_model:
                if (args.empty())
                    return refresh_models(owner, joiner);
                break;
            default:
                break;
            }
            return HumanRefused{HumanRefusal::unknown_command};
        }
        if (auto code = discard_all(); code != control::PendingCode::ok)
            return pending_failure(code);
        if (auto cleanup = clear_reset(owner))
            return HumanFailed{HumanError::reset_prepare, {}, transfer::move(cleanup)};
        return run_text(owner, joiner, transfer::move(input).text, *transfer::move(now), false);
    }
};
HumanDialogueSession::HumanDialogueSession(HumanSessionOptions options)
    : impl_(std::make_unique<Impl>(options)) {}
HumanDialogueSession::~HumanDialogueSession() {
    if (!impl_->close())
        std::fputs("native human control session cleanup failed\n", stderr);
}
bool HumanDialogueSession::configure_identity(std::string database,
                                              std::optional<std::string> fixture) {
    return impl_->configure_identity(transfer::move(database), transfer::move(fixture));
}
bool HumanDialogueSession::initialize_identity(bool cold, IdentityReceiptJoiner* joiner) {
    return impl_->initialize_identity(cold, joiner);
}
bool HumanDialogueSession::configure_refresh(port::Owner<HumanModelRefreshSource> source) {
    return impl_->configure_refresh(transfer::move(source));
}
PluginCommandReceipt HumanDialogueSession::publish_plugin_commands(PluginCommands update,
                                                                   PluginPublishBarrier barrier) {
    return impl_->publish_plugin_commands(transfer::move(update), transfer::move(barrier));
}
bool HumanDialogueSession::admits_plugin_command(PluginCommandCall call) const {
    return impl_->admits_plugin_command(transfer::move(call));
}
PluginActionResolution HumanDialogueSession::resolve_plugin_action(PluginActionQuery query) const {
    return impl_->resolve_plugin_action(transfer::move(query));
}
bool HumanDialogueSession::activate(std::uint64_t generation) {
    return impl_->activate(generation);
}
bool HumanDialogueSession::close() {
    return impl_->close();
}
ConfigurationReply HumanDialogueSession::configuration(ConfigurationQuery query,
                                                       IdentityReceiptJoiner* joiner) {
    return impl_->configuration(query, joiner);
}
ConfigurationStep HumanDialogueSession::begin_configuration(ConfigurationQuery query) {
    return impl_->begin_configuration(query);
}
ConfigurationStep HumanDialogueSession::resume_configuration(ConfigurationReadWake wake) {
    return impl_->resume_configuration(wake);
}
HumanReply HumanDialogueSession::consume(DialogueOwner* owner, DialogueJoiner* joiner,
                                         HumanLine input) {
    return impl_->consume(owner, joiner, transfer::move(input), &impl_->configuration_slot);
}
HumanReply HumanDialogueSession::consume(DialogueOwner* owner, DialogueJoiner* joiner,
                                         HumanLine input, ConfigurationPort* configuration) {
    return impl_->consume(owner, joiner, transfer::move(input), configuration);
}
HumanTextRecipe HumanDialogueSession::prepare_text_recipe(DialogueOwner* owner,
                                                          DialogueJoiner* joiner) {
    return impl_->prepare_text_recipe(owner, joiner);
}
AutoProfileResult HumanDialogueSession::auto_profile(AutoProfileInput input) {
    return impl_->auto_profile(transfer::move(input));
}
HumanReply HumanDialogueSession::active_panel() {
    return impl_->active_panel();
}
HumanControlPlan HumanDialogueSession::classify_control(std::string text) const {
    return impl_->classify_control(transfer::move(text));
}
std::optional<channel::CommandMenu> HumanDialogueSession::command_menu() {
    return impl_->command_menu();
}
HumanPanelSelection HumanDialogueSession::select_panel(HumanMenuChoice input, std::uint64_t scope) {
    return impl_->select_panel(transfer::move(input), scope);
}
HumanResidentStep HumanDialogueSession::begin_resident_control(HumanLine line) {
    return impl_->begin_resident_control(transfer::move(line));
}
HumanResidentStep
HumanDialogueSession::begin_resident_hot_compact(m::budget::PaidHotCompact permit) {
    return impl_->begin_resident_hot_compact(transfer::move(permit));
}
HumanResidentStep HumanDialogueSession::resume_resident_control(HumanResidentContinuation next,
                                                                CatalogueControlResult result,
                                                                DialogueEpochResult observed) {
    return impl_->resume_resident_control(transfer::move(next), transfer::move(result),
                                          transfer::move(observed));
}
bool HumanDialogueSession::abandon_resident_control() {
    return impl_->abandon_resident_control();
}
bool HumanDialogueSession::retire_resident_advice(std::uint64_t scope) {
    return impl_->retire_resident_advice(scope);
}
std::uint64_t HumanDialogueSession::generation() const noexcept {
    return impl_->generation();
}
bool HumanDialogueSession::consuming() const noexcept {
    return impl_->consuming();
}
}
