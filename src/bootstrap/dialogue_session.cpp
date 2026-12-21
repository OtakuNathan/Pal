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
#include <thread>
#define SM_DEF "human_session_phase.inc"
#include "jacquard/machine.hpp"
#define SM_DEF "human_resident_control_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::bootstrap {
namespace m = model;

bool compact_complete(DialogueCompactReport const& value) noexcept {
    return value.ready && value.installed && !value.failure && !value.cleanup &&
           !value.candidate_failure && !value.cancelled && value.reconciliation &&
           value.checkpoint && value.checkpoint->transport.ok() &&
           value.checkpoint->reply.failure.ok();
}
namespace {
// Cold/control-only profile reads use the actual Identity repository and
// projection. L1, not this detached snapshot, owns the committed preamble.
class IdentitySource final {
    std::unique_ptr<identity::ReadLane> owner_;
    identity::PromptText current_;
    std::string archive_timezone_ = "UTC";
    using ProfileResult = std::variant<identity::PromptText, HumanIdentityEvidence>;
    static HumanIdentityEvidence storage_facts(identity::StorageReply const& value) {
        return {{}, value.code, value.extent, value.sqlite_code, value.cleanup_code};
    }
    static ProfileResult project(identity::ReadOutcome outcome) {
        if (auto* failure = std::get_if<identity::ReadFailure>(&outcome)) {
            auto facts =
                failure->joined ? storage_facts(*failure->joined) : HumanIdentityEvidence{};
            facts.transport = failure->transport;
            return facts;
        }
        auto projected = std::get<identity::ServiceReply>(std::move(outcome));
        if (!projected.storage || !projected.snapshot.persona ||
            prompt::trim_render_text(projected.prompt.system).empty() ||
            !ir::valid_utf8(projected.prompt.system) ||
            !ir::valid_utf8(projected.prompt.developer)) {
            auto facts = storage_facts(projected.storage);
            facts.invalid_profile = bool(projected.storage);
            return facts;
        }
        return std::move(projected.prompt);
    }
    using ProfileStep =
        std::variant<identity::PromptText, HumanIdentityEvidence, IdentityPromptWait>;

    identity::ReadOutcome perform(identity::ReadOperation operation,
                                  IdentityReceiptJoiner& joiner) {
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
                                                 std::move(received.reply.storage)};
                return std::move(received.reply);
            }
            if (!received.transport.ok())
                return owner_->failed_wait(admitted.ticket, received.transport.system
                                                                ? received.transport.system
                                                                : UV_EIO);
            if (auto error = joiner.wait_identity(owner_->wake_fd()))
                return owner_->failed_wait(admitted.ticket, error);
        }
    }

  public:
    [[nodiscard]] bool configure(std::string database, std::optional<std::string> fixture) {
        if (fixture) {
            if (!ir::valid_utf8(*fixture) || fixture->find('\0') != fixture->npos ||
                prompt::trim_render_text(*fixture).empty())
                return false;
            current_.system = std::move(*fixture);
            return true;
        }
        owner_ = std::make_unique<identity::ReadLane>(std::move(database));
        if (!owner_->status().ok() || !owner_->storage_status())
            return false;
        auto calendar = owner_->archive_timezone();
        if (!calendar.storage)
            return false;
        if (calendar.timezone && !calendar.timezone->empty()) {
            namespace dates = persistence::archive_calendar;
            if (dates::resolve({*calendar.timezone, {}}).code == dates::Code::ok)
                archive_timezone_ = std::move(*calendar.timezone);
            else
                std::fputs(
                    "Native identity: invalid configured archive timezone; using UTC (legacy calendar policy).\n",
                    stderr);
        }
        return true;
    }
    [[nodiscard]] bool initialize(bool cold, IdentityReceiptJoiner& joiner) {
        // Existing History is the authority for its fixed preamble. A broken
        // pending profile cannot block a restored warm epoch or direct switch.
        if (!owner_ || !cold)
            return true;
        auto candidate = read(joiner);
        if (!candidate)
            return false;
        current_ = std::move(*candidate);
        return true;
    }
    [[nodiscard]] bool persisted() const noexcept {
        return bool(owner_);
    }
    [[nodiscard]] std::string archive_timezone() const {
        return archive_timezone_;
    }
    [[nodiscard]] std::optional<identity::PromptText> read(IdentityReceiptJoiner& joiner) {
        if (!owner_)
            return current_;
        auto result = project(perform(identity::ReadOperation::prompt, joiner));
        if (auto* profile = std::get_if<identity::PromptText>(&result))
            return std::move(*profile);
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
                              project(std::move(value)));
        };
        if (wake.system)
            return finish(
                owner_->failed_wait(persistence::JournalNumber{wake.wait.sequence}, wake.system));
        auto received = owner_->take(persistence::JournalNumber{wake.wait.sequence});
        if (received.ready) {
            if (!received.transport.ok())
                return finish(
                    identity::ReadFailure{received.transport, std::move(received.reply.storage)});
            return finish(std::move(received.reply));
        }
        if (!received.transport.ok())
            return finish(owner_->failed_wait(persistence::JournalNumber{wake.wait.sequence},
                                              received.transport.system ? received.transport.system
                                                                        : UV_EIO));
        return wake.wait;
    }
    ConfigurationReply configuration(bool refresh, IdentityReceiptJoiner& joiner) {
        auto result = perform(
            refresh ? identity::ReadOperation::refresh : identity::ReadOperation::inspect, joiner);
        return std::visit([](auto value) -> ConfigurationReply { return value; },
                          std::move(result));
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
                return ConfigurationReply{
                    identity::ReadFailure{received.transport, std::move(received.reply.storage)}};
            return ConfigurationReply{std::move(received.reply)};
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
        current_ = std::move(value);
    }
    void retire_cold() {
        if (owner_)
            current_ = {};
    }
    [[nodiscard]] static std::vector<prompt::EpochContribution>
    contributions(identity::PromptText const& text, bool cold) {
        std::vector<prompt::EpochContribution> result{
            {{"identity", "system", "", "", 10, 0, true, false, false},
             {"identity.prompt.default", "", false, false},
             cold ? std::optional<std::string>(text.system) : std::nullopt,
             {}}};
        if (!text.developer.empty())
            result.push_back(
                {{"persona", "developer", "Pal Persona Defaults", "", 11, 0, true, false, false},
                 {"identity.prompt.default", "", false, false},
                 cold ? std::optional<std::string>(text.developer) : std::nullopt,
                 {}});
        return result;
    }
    [[nodiscard]] std::vector<prompt::EpochContribution> contributions(bool cold) const {
        return contributions(current_, cold);
    }
};
class ConfigurationJoiner final : public DialogueJoiner {
    DialogueJoiner& target_;
    ConfigurationPort& configuration_;

  public:
    ConfigurationJoiner(DialogueJoiner& target, ConfigurationPort& owner)
        : target_(target), configuration_(owner) {}
    int wait_identity(int fd) override {
        return target_.wait_identity(fd);
    }
    std::optional<DialogueStep> finish(DialogueOwner& owner, DialogueStep step) override {
        return target_.finish_with_configuration(owner, std::move(step), configuration_);
    }
    std::optional<DialogueStep> finish_text(DialogueOwner& owner, DialogueStep step,
                                            HumanSideIngress& ingress) override {
        return target_.finish_text_with_configuration(owner, std::move(step), ingress,
                                                      configuration_);
    }
};
std::optional<ir::MessageBatch> fixed_prompt(std::string epoch,
                                             std::vector<prompt::EpochContribution> contributions) {
    auto prepared = prompt::prepare_fixed_epoch(std::move(epoch), std::move(contributions));
    if (auto* batch = std::get_if<ir::MessageBatch>(&prepared); batch && *batch)
        return std::move(*batch);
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
    while (at < raw.size() && !utf8::consume_whitespace(raw, at)) {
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
    auto command = control::lex_command(std::move(text));
    if (command.name != "btw")
        return {};
    return side_question_body(std::move(command.raw));
}
class BoundText final : public HumanSideIngress {
    m::HostGenerationPolicyQuery policy_;
    m::budget::Surface surface_;
    m::budget::Limits limits_;
    std::vector<prompt::EpochContribution> cold_, warm_;
    std::uint32_t timeout_;
    bool streaming_;
    std::uint64_t scope_;

  public:
    BoundText(m::HostGenerationPolicyQuery policy, m::budget::Surface surface,
              m::budget::Limits limits, std::vector<prompt::EpochContribution> cold,
              std::vector<prompt::EpochContribution> warm, std::uint32_t timeout, bool streaming,
              std::uint64_t scope)
        : policy_(std::move(policy)), surface_(std::move(surface)), limits_(limits),
          cold_(std::move(cold)), warm_(std::move(warm)), timeout_(timeout), streaming_(streaming),
          scope_(scope) {}
    HumanSideStart open(DialogueOwner& owner, prompt::EpochObservation epoch, std::string text,
                        std::string now, bool transient) {
        auto id = identifier();
        if (!id)
            return HumanFailed{HumanError::turn_prepare};
        auto policy = policy_;
        policy.timestamp = now;
        auto contributions = epoch.cold() ? cold_ : warm_;
        return owner.begin({*id, *id + "-user", std::move(text), std::move(now), *id + "-assistant",
                            "pal:resident:ordinary", std::move(epoch), std::move(contributions),
                            prompt::RuntimePlacement::history, std::move(policy), surface_, limits_,
                            timeout_, streaming_, transient});
    }
    HumanSideStart begin(DialogueOwner& owner, HumanLine input) override {
        if (!input.scope || input.scope == scope_)
            return HumanFailed{HumanError::invalid_input};
        auto text = side_question(std::move(input.text));
        if (!text)
            return HumanRefused{HumanRefusal::unknown_command};
        auto now = dialogue_timestamp();
        if (!now)
            return HumanFailed{HumanError::timestamp};
        auto observed = owner.side_epoch();
        if (auto* failure = std::get_if<DialogueFault>(&observed))
            return HumanFailed{HumanError::turn_prepare, {}, std::move(*failure)};
        return open(owner, std::get<prompt::EpochObservation>(std::move(observed)),
                    std::move(*text), std::move(*now), true);
    }
};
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
        values[slot] = declaration;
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
    for (auto& c : args[0])
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c + ('a' - 'A'));
    if (args[0] == "start")
        return HumanLogRequest{true};
    if (args[0] == "end")
        return HumanLogRequest{false};
    return {};
}
std::optional<Command> declared_command(std::string_view name) {
    if (name.empty())
        return {};
    for (auto const& declaration : human_commands) {
        if (declaration.name == name ||
            std::ranges::find(declaration.aliases, name) != declaration.aliases.end())
            return declaration.command;
    }
    return {};
}
HumanControlPlan command_plan(control::CommandLexeme command, std::optional<Command> kind) {
    auto found =
        std::ranges::find_if(human_commands, [&](auto const& row) { return kind == row.command; });
    if (found == human_commands.end())
        return {HumanControlRoute::catalogue, std::move(command.raw)};
    auto route = found->ingress;
    if (route == HumanControlRoute::side_question) {
        auto question = side_question_body(std::move(command.raw));
        if (!question)
            return {HumanControlRoute::invalid_side_question, {}};
        return {route, std::move(*question)};
    }
    if (route == HumanControlRoute::review_open) {
        if (command.arguments.size() > 1)
            return {HumanControlRoute::invalid_review, {}};
        return {route,
                command.arguments.empty() ? std::string{} : std::move(command.arguments.front())};
    }
    if (!command.arguments.empty())
        route = HumanControlRoute::catalogue;
    return {route,
            std::move(command.raw),
            {},
            kind == Command::control && command.arguments.empty(),
            kind == Command::compact && command.arguments.empty()};
}
template <class T> T* receipt(HumanControlEvidence& result) {
    return result.receipt ? std::get_if<T>(&result.receipt->value) : nullptr;
}
HumanControlEvidence evidence(std::optional<DialogueStep> step) {
    if (!step)
        return {};
    if (auto* value = std::get_if<DialogueControlReceipt>(&*step))
        return {std::move(*value), {}};
    if (auto* fault = std::get_if<DialogueFault>(&*step))
        return {{}, std::move(*fault)};
    return {};
}
HumanControlEvidence control(DialogueOwner& owner, DialogueJoiner& joiner,
                             DialogueControlInput input) {
    return evidence(joiner.finish(owner, owner.control(std::move(input))));
}
HumanReply catalogue_exchange(DialogueOwner& owner, DialogueJoiner& joiner,
                              HumanCatalogueOperation operation) {
    auto input = std::visit([](auto value) -> DialogueControlInput { return value; },
                            std::move(operation.input));
    return human_catalogue_reply(std::move(operation.expected),
                                 joiner.finish(owner, owner.control(std::move(input))));
}
}
HumanCatalogueOperation human_catalogue_view(std::uint64_t generation) {
    return {m::HostCatalogueViewQuery{generation}, {HumanCatalogueCommand::list_models, {}}};
}
HumanCatalogueOperation human_target_effort(std::uint64_t generation, std::string endpoint,
                                            std::string timestamp) {
    auto expected = endpoint;
    return {
        m::HostCatalogueEffortRead{generation, std::move(endpoint), false, std::move(timestamp)},
        {HumanCatalogueCommand::target_effort, std::move(expected)}};
}
HumanCatalogueOperation human_current_effort(std::uint64_t generation, std::string timestamp) {
    return {m::HostCatalogueEffortRead{generation, {}, false, std::move(timestamp)},
            {HumanCatalogueCommand::current_effort, {}}};
}
HumanCatalogueOperation human_commit_effort(std::uint64_t generation, std::string level,
                                            std::string timestamp) {
    return {m::HostCatalogueEffortCommit{generation, {}, std::move(level), std::move(timestamp)},
            {HumanCatalogueCommand::commit_effort, {}}};
}
static std::optional<HumanCatalogueOperation> human_cache_policy(std::vector<std::string> args,
                                                                 std::string timestamp) {
    m::cache_configuration::Patch patch;
    if (!args.empty()) {
        if (args.size() != 1)
            return {};
        if (args.front() == "reminder")
            patch.mode = m::cache_configuration::Mode::reminder;
        else if (args.front() == "keep-alive")
            patch.mode = m::cache_configuration::Mode::keep_alive;
        else
            return {};
    }
    auto expected = patch.mode;
    return HumanCatalogueOperation{
        m::cache_configuration::Command{std::move(patch), std::move(timestamp)},
        {HumanCatalogueCommand::cache_policy, {}, expected}};
}
HumanReply human_catalogue_reply(HumanCatalogueExpectation expected,
                                 std::optional<DialogueStep> step) {
    auto exchange = evidence(std::move(step));
    switch (expected.command) {
    case HumanCatalogueCommand::list_models: {
        auto* value = receipt<m::HostCatalogueViewReceipt>(exchange);
        if (!value || value->code != m::HostCatalogCode::ok)
            return HumanFailed{HumanError::catalogue_view, std::move(exchange)};
        return std::move(*value);
    }
    case HumanCatalogueCommand::target_effort: {
        auto* value = receipt<m::HostCatalogueEffortReadReceipt>(exchange);
        if (!value || value->code != m::HostCatalogCode::ok || !value->storage ||
            value->storage.extent != m::settings::Extent::not_applied)
            return HumanFailed{HumanError::effort_read, std::move(exchange)};
        if (value->rejected)
            return HumanRefused{HumanRefusal::effort, std::move(exchange)};
        if (value->entries.empty())
            return HumanRefused{HumanRefusal::unknown_endpoint, std::move(exchange)};
        if (value->entries.size() != 1 || value->entries.front().endpoint != expected.endpoint)
            return HumanFailed{HumanError::effort_read, std::move(exchange)};
        return std::move(*value);
    }
    case HumanCatalogueCommand::current_effort: {
        auto* value = receipt<m::HostCatalogueEffortReadReceipt>(exchange);
        if (!value || value->code != m::HostCatalogCode::ok || !value->storage)
            return HumanFailed{HumanError::effort_read, std::move(exchange)};
        if (!expected.endpoint.empty() &&
            (value->entries.size() != 1 || value->entries.front().endpoint != expected.endpoint))
            return HumanRefused{HumanRefusal::no_confirmation};
        if (value->entries.empty() && !value->rejected)
            return HumanRefused{HumanRefusal::no_active_model, std::move(exchange)};
        return std::move(*value);
    }
    case HumanCatalogueCommand::cache_policy: {
        auto* value = receipt<m::HostCacheConfigurationObservation>(exchange);
        if (!value)
            return HumanFailed{HumanError::cache_policy, std::move(exchange)};
        auto const& config = value->configuration;
        auto extent =
            expected.cache_mode ? m::settings::Extent::committed : m::settings::Extent::not_applied;
        if (config.storage &&
            (!config.current || !config.previous || config.storage.extent != extent ||
             (expected.cache_mode && config.current->mode != *expected.cache_mode)))
            return HumanFailed{HumanError::cache_policy, std::move(exchange)};
        // Failed storage receipts retain their exact extent in the human presentation.
        return std::move(*value);
    }
    case HumanCatalogueCommand::commit_effort: {
        auto* value = receipt<m::HostCatalogueEffortReceipt>(exchange);
        if (!value || value->code != m::HostCatalogCode::ok || !value->setting.storage ||
            !value->setting.view || value->setting.storage.extent != m::settings::Extent::committed)
            return HumanRefused{HumanRefusal::effort, std::move(exchange)};
        return std::move(*value);
    }
    }
    return HumanFailed{HumanError::not_ready, std::move(exchange)};
}
std::optional<std::string> human_side_question(std::string text) {
    return side_question(std::move(text));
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
    auto command = control::lex_command(std::move(text));
    auto kind = declared_command(command.name);
    auto plan = command_plan(std::move(command), kind);
    if (plan.compact)
        return HumanImmediateControl::compact;
    return immediate_control(plan.route);
}

HumanReply human_text_result(std::optional<DialogueStep> step) {
    if (!step)
        return HumanFailed{HumanError::turn_wait};
    if (auto* fault = std::get_if<DialogueFault>(&*step))
        return HumanFailed{HumanError::turn, {}, std::move(*fault)};
    if (auto* result = std::get_if<DialogueTurn>(&*step))
        return std::move(*result);
    return HumanFailed{HumanError::turn};
}
class HumanDialogueSession::Impl final : public ConfigurationPort {
    struct Phase final : jacquard::HumanSessionPhase::Machine<Phase> {
        struct Rules {
            template <State F, Event E, State T>
            constexpr bool operator()(trans_t<F, E, T>, Phase&) const noexcept {
                return true;
            }
        };
        using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
    };
    static_assert(Phase::validate_rulebook());
    using S = Phase::State;
    using E = Phase::Event;
    struct ResidentPhase final : jacquard::HumanResidentControlPhase::Machine<ResidentPhase> {
        struct Rules {
            template <State F, Event E, State T>
            constexpr bool operator()(trans_t<F, E, T>, ResidentPhase&) const noexcept {
                return true;
            }
        };
        using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
    };
    static_assert(ResidentPhase::validate_rulebook());
    using RS = ResidentPhase::State;
    using RE = ResidentPhase::Event;
    ResidentPhase resident_phase_;

    const std::thread::id owner_ = std::this_thread::get_id();
    Phase phase_;
    HumanSessionOptions options_;
    std::unique_ptr<IdentitySource> identity_;
    std::unique_ptr<HumanModelRefreshSource> refresh_source_;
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
        } else if (std::ranges::any_of(plugin_commands_, [&](auto const& row) {
                       return row.second.owner == update.owner;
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
                routes_ = std::move(candidate);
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
        for (auto const& [mount, group] : plugin_commands_)
            if (mount != update.previous_mount)
                for (auto const& row : group.declarations)
                    if (row.info.public_menu &&
                        channel::menu_description_present(row.info.description))
                        ++visible;
        control::Contribution contribution{"plugin:" + update.owner, {}};
        std::set<std::uint64_t> slots;
        std::uint64_t parser_slot = 0;
        for (auto const& key : update.interactions) {
            if (!valid_human_text(key) || control::trim(key) != key)
                return {Code::invalid};
            contribution.routes.push_back({control::RouteKind::interaction, key, ++parser_slot});
        }
        for (auto& command : update.declarations) {
            if (!command.interaction_key.empty() &&
                std::ranges::find(update.interactions, command.interaction_key) ==
                    update.interactions.end())
                return {Code::invalid};
            auto& info = command.info;
            if (!command.slot || !slots.insert(command.slot).second ||
                !valid_human_text(info.description) || !valid_human_text(info.usage))
                return {Code::invalid};
            if (!valid_human_text(command.panel_label) || command.panel_label.size() > 256 ||
                !valid_human_text(info.name))
                return {Code::invalid};
            info.name = control::name_token(std::move(info.name));
            if (info.name.empty())
                return {Code::invalid};
            if (info.public_menu && channel::menu_description_present(info.description)) {
                if (!channel::valid_menu_entry(info.name, info.description))
                    return {Code::invalid};
                if (++visible > channel::command_menu_capacity)
                    return {Code::full};
            }
            if (info.usage.empty())
                info.usage = "/" + info.name;
            auto add = [&](std::string name) {
                // Reserve even optional domain commands when their owner is absent.
                if (declared_command(name))
                    return false;
                contribution.routes.push_back(
                    {control::RouteKind::command, std::move(name), command.slot});
                return true;
            };
            if (!add(info.name))
                return {Code::conflict};
            std::vector<std::string> normalized;
            for (auto& value : command.aliases) {
                if (!valid_human_text(value))
                    return {Code::invalid};
                auto alias = control::name_token(std::move(value));
                if (alias.empty() || alias == info.name)
                    continue;
                if (!add(alias))
                    return {Code::conflict};
                normalized.push_back(std::move(alias));
            }
            command.aliases = std::move(normalized);
        }
        slots.clear();
        for (auto& action : update.actions) {
            if (!valid_human_text(action.kind) || !action.slot ||
                !slots.insert(action.slot).second ||
                (action.access != execution::GateMode::shared &&
                 action.access != execution::GateMode::exclusive))
                return {Code::invalid};
            action.kind = control::trim(std::move(action.kind));
            contribution.routes.push_back({control::RouteKind::action, action.kind, action.slot});
        }
        std::vector<control::MountNumber> retired;
        if (update.previous_mount)
            retired.push_back({update.previous_mount});
        std::vector<control::Contribution> batch;
        batch.push_back(std::move(contribution));
        auto candidate = routes_;
        auto result = candidate.replace_batch(std::move(retired), std::move(batch));
        if (result.code != Code::ok)
            return {result.code};
        auto mount = result.mounts.front().value;
        std::map<std::uint64_t, PluginCommands> pending;
        auto previous = update.previous_mount;
        pending.emplace(mount, std::move(update));
        if (barrier && !barrier())
            return {Code::io_error};
        routes_ = std::move(candidate);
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
        if (!admits_plugin_command(std::move(query.source)))
            return Code::withdrawn;
        auto pin = routes_.resolve({control::RouteKind::action, std::move(query.kind)});
        if (pin.code != Code::ok)
            return pin.code;
        if (pin.mount != mount)
            return Code::wrong_mount;
        auto const& group = plugin_commands_.find(mount)->second;
        auto command =
            std::ranges::find(group.declarations, command_slot, &PluginCommandDeclaration::slot);
        if (command == group.declarations.end())
            return Code::invalid;
        auto const& actions = group.actions;
        auto found = std::ranges::find(actions, pin.slot, &PluginActionDeclaration::slot);
        if (found == actions.end())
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
            !routes_.matches(
                {{control::RouteKind::command, std::move(call.name)}, call.mount, call.slot}))
            return false;
        if (!call.from_panel)
            return call.interaction_key.empty() && !call.interaction_slot &&
                   call.interaction_id.empty();
        auto const& rows = it->second.declarations;
        auto row = std::ranges::find(rows, call.slot, &PluginCommandDeclaration::slot);
        if (row == rows.end() || row->panel_label.empty() ||
            row->interaction_key != call.interaction_key)
            return false;
        if (call.interaction_key.empty())
            return !call.interaction_slot;
        return !call.interaction_id.empty() &&
               routes_.matches({{control::RouteKind::interaction, std::move(call.interaction_key)},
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
        auto action = std::move(found->action);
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
                    return {true, "model", {std::move(value.endpoint)}, {}};
                } else if constexpr (std::is_same_v<T, MenuTargetEffort>)
                    return {true, "model", {std::move(value.endpoint), std::move(value.level)}, {}};
                else if constexpr (std::is_same_v<T, MenuCurrentEffort>)
                    return {true, "think", {std::move(value.level)}, {}};
                else if constexpr (std::is_same_v<T, MenuBackToPanel>)
                    return {true, "control", {}, {}};
                else if constexpr (std::is_same_v<T, MenuBackToModels>)
                    return {true, "model", {}, {}};
                else
                    return {false, {}, {}, {}};
            },
            std::move(action));
    }
    using MenuProjection = std::variant<std::optional<HumanMenuCard>, HumanFailed>;
    MenuProjection publish_menu(HumanCatalogueCommand command, HumanReply const& reply,
                                bool from_models) {
        std::vector<std::pair<std::string, MenuAction>> choices;
        if (auto* view = std::get_if<m::HostCatalogueViewReceipt>(&reply);
            view && command == HumanCatalogueCommand::list_models) {
            if (view->generation != generation_)
                return HumanFailed{HumanError::catalogue_view};
            for (auto const& entry : view->entries) {
                auto label = entry.model;
                if (entry.public_summary) {
                    auto parsed = ir::parse_json(*entry.public_summary);
                    auto* row = std::get_if<ir::Json>(&parsed);
                    if (row && row->is_object() && (*row)["endpoint_id"] == entry.endpoint &&
                        (*row)["display_name"].is_string() && (*row)["display_name"] != "")
                        label = (*row)["display_name"].get<std::string>();
                }
                if (label.empty())
                    label = entry.endpoint;
                else if (label != entry.endpoint)
                    label += " (" + entry.endpoint + ")";
                if (label.size() > 247)
                    label = entry.endpoint;
                bool active = view->selected == entry.endpoint;
                choices.emplace_back((active ? "[active] " : "") + label,
                                     MenuEndpoint{entry.endpoint, active});
            }
            choices.emplace_back("Back", MenuBackToPanel{});
        } else if (auto* view = std::get_if<m::HostCatalogueEffortReadReceipt>(&reply);
                   view && (command == HumanCatalogueCommand::target_effort ||
                            command == HumanCatalogueCommand::current_effort)) {
            if (view->entries.size() != 1)
                return std::optional<HumanMenuCard>{};
            auto const& entry = view->entries.front();
            for (auto const& level : entry.levels) {
                if (command == HumanCatalogueCommand::target_effort)
                    choices.emplace_back(level, MenuTargetEffort{entry.endpoint, level});
                else
                    choices.emplace_back((entry.effective == level ? "[active] " : "") + level,
                                         MenuCurrentEffort{entry.endpoint, level});
            }
            if (command == HumanCatalogueCommand::target_effort || from_models)
                choices.emplace_back("Back to models", MenuBackToModels{});
            else
                choices.emplace_back("Back", MenuBackToPanel{});
        }
        if (command == HumanCatalogueCommand::cache_policy) {
            auto* view = std::get_if<m::HostCacheConfigurationObservation>(&reply);
            if (!view || !view->configuration.storage || !view->configuration.current)
                return std::optional<HumanMenuCard>{};
            bool keep =
                view->configuration.current->mode == m::cache_configuration::Mode::keep_alive;
            choices.emplace_back(keep ? "reminder" : "> reminder",
                                 PanelCommand{Command::cache_policy, "reminder"});
            choices.emplace_back(keep ? "> keep-alive" : "keep-alive",
                                 PanelCommand{Command::cache_policy, "keep-alive"});
            choices.emplace_back("Back", PanelCommand{Command::control});
            return publish_choices(HumanMenuKind::panel, std::move(choices));
        }
        return publish_choices(HumanMenuKind::model, std::move(choices));
    }
    MenuProjection publish_panel(HumanReply const& reply) {
        auto* catalogue = std::get_if<HumanCommandCatalog>(&reply);
        if (!catalogue)
            return std::optional<HumanMenuCard>{};
        std::vector<std::pair<std::string, MenuAction>> choices;
        for (auto const& row : catalogue->commands) {
            auto kind = declared_command(row.name);
            if (!kind) {
                auto pin = routes_.resolve({control::RouteKind::command, row.name});
                auto it = plugin_commands_.find(pin.mount);
                if (pin.code != execution::GateCode::ok || it == plugin_commands_.end())
                    return HumanFailed{HumanError::catalogue_view};
                auto const& group = it->second;
                auto item = std::ranges::find(group.declarations, pin.slot,
                                              &PluginCommandDeclaration::slot);
                if (item == group.declarations.end() || item->info.name != row.name)
                    return HumanFailed{HumanError::catalogue_view};
                if (!item->panel_label.empty()) {
                    PluginCommandCall call{
                        group.owner, row.name, pin.mount, group.binding_generation,
                        pin.slot,    {},       true,      item->interaction_key};
                    if (!call.interaction_key.empty()) {
                        auto parser = routes_.resolve(
                            {control::RouteKind::interaction, call.interaction_key});
                        if (parser.code != execution::GateCode::ok || parser.mount != pin.mount)
                            return HumanFailed{HumanError::catalogue_view};
                        call.interaction_slot = parser.slot;
                    }
                    choices.emplace_back(item->panel_label, std::move(call));
                }
                continue;
            }
            auto declaration = command_slots[static_cast<std::size_t>(*kind)];
            if (!declaration || declaration->name != row.name)
                return HumanFailed{HumanError::catalogue_view};
            if (!declaration->panel_label.empty())
                choices.emplace_back(std::string(declaration->panel_label), PanelCommand{*kind});
        }
        return publish_choices(HumanMenuKind::panel, std::move(choices));
    }
    MenuProjection publish_choices(HumanMenuKind kind,
                                   std::vector<std::pair<std::string, MenuAction>> choices) {
        if (draft_ || menu_)
            return pending_failure(control::PendingCode::busy);
        // Presentation is optional for empty or exceptionally large catalogs.
        // The full text view remains authoritative, never truncated.
        if (choices.empty() || choices.size() > 128 ||
            std::ranges::any_of(choices, [](auto const& row) {
                return row.first.empty() || row.first.size() > 256;
            }))
            return std::optional<HumanMenuCard>{};
        auto id = identifier();
        // Browsing is bounded by replacement, scope and generation, not reading speed.
        if (!id)
            return HumanFailed{HumanError::pending_control};
        HumanMenuCard card{
            (kind == HumanMenuKind::model ? "model_menu_" : "control_panel_") + *id, {}, kind};
        MenuDraft pending{card.identity, 0, generation_, {}, kind};
        for (auto& [label, action] : choices) {
            auto token = identifier();
            if (!token || std::ranges::find(pending.bindings, *token, &MenuBinding::token) !=
                              pending.bindings.end())
                return HumanFailed{HumanError::pending_control};
            card.buttons.push_back({std::move(label), *token});
            pending.bindings.push_back({std::move(*token), std::move(action)});
        }
        auto opened = pending_.publish({menu_key(scope_, kind), card.identity,
                                        std::numeric_limits<std::uint64_t>::max(), true,
                                        control::PendingStage::waiting});
        if (opened.code != control::PendingCode::ok)
            return pending_failure(opened.code);
        if (!opened.token || opened.retired || opened.stage != control::PendingStage::waiting)
            return pending_failure(control::PendingCode::invalid);
        pending.token = opened.token;
        menu_ = std::move(pending);
        return std::optional<HumanMenuCard>{std::move(card)};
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
                                               std::string choice_token = {}) {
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
        draft_ = Draft{kind, std::move(request), ticket, receipt.token, std::move(choice_token)};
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
        return owner_ == std::this_thread::get_id();
    }
    HumanReply refresh_models(DialogueOwner& owner, DialogueJoiner& joiner) {
        if (!refresh_source_)
            return HumanRefreshSourceRefused{HumanRefreshSourceError::unavailable};
        auto source = refresh_source_->read();
        if (auto* failure = std::get_if<HumanRefreshSourceError>(&source))
            return HumanRefreshSourceRefused{*failure};
        return refresh_result(
            control(owner, joiner,
                    DialogueCatalogueRefreshRequest{
                        {generation_, std::get<m::HostEndpointPolicyQuery>(std::move(source))}}));
    }
    HumanReply refresh_result(HumanControlEvidence exchange) {
        auto* refreshed = receipt<m::HostCatalogueRefreshReceipt>(exchange);
        if (!refreshed)
            return HumanFailed{HumanError::refresh_wait, std::move(exchange)};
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
            return std::move(*refreshed);
        }
        if (refreshed->published)
            generation_ = refreshed->generation;
        return std::move(*refreshed);
    }
    [[nodiscard]] std::vector<prompt::EpochContribution>
    next_authors(std::vector<prompt::EpochContribution> authors) const {
        if (identity_->persisted() && options_.tool_guidance)
            return prompt::with_tool_authors(std::move(authors), options_.tool_guidance());
        return authors;
    }
    [[nodiscard]] std::vector<prompt::EpochContribution>
    persisted_authors(identity::PromptText const& text) const {
        return next_authors(
            prompt::with_core_fixed_authors(IdentitySource::contributions(text, true)));
    }
    [[nodiscard]] std::vector<prompt::EpochContribution> configured_authors(bool cold) const {
        auto result = identity_->contributions(cold);
        if (cold && identity_->persisted())
            return prompt::with_core_fixed_authors(std::move(result));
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
    static m::budget::Surface surface(bool advice = false) {
        ir::Policy value;
        value.tool_choice = "none";
        return {std::move(value), {}, advice ? "" : "pal:resident", "", ""};
    }
    m::budget::Limits limits() const {
        return {0, 0, 0, options_.context_margin, 0, 0, false, false, false, true};
    }

    std::optional<DialogueFault> clear_reset(DialogueOwner& owner) {
        return owner.cancel_reset_offer();
    }
    struct ResetOfferPresentation {
        HumanReply reply;
        bool discard = false;
    };
    static std::optional<bool> reset_offer_scope(std::vector<std::string> const& args) {
        if (args.empty())
            return false;
        if (args.size() != 1)
            return {};
        std::string flag = args[0];
        for (auto& ch : flag)
            if (ch >= 'A' && ch <= 'Z')
                ch = static_cast<char>(ch + ('a' - 'A'));
        if (flag == "all")
            return true;
        return {};
    }
    ResetOfferPresentation
    reset_offer_result(std::variant<DialogueResetOffer, DialogueFault> offered) {
        if (auto* rejected = std::get_if<DialogueFault>(&offered))
            return {HumanResetRefused{std::move(*rejected)}};
        auto offer = std::get<DialogueResetOffer>(offered);
        if (!draft_ || draft_->ticket != offer.ticket ||
            draft_->clear_personal != offer.clear_personal) {
            if (auto code = discard(DraftKind::reset); code != control::PendingCode::ok)
                return {pending_failure(code), true};
            auto id = identifier();
            if (!id)
                return {HumanFailed{HumanError::reset_prepare}, true};
            auto code = publish(DraftKind::reset, "reset_" + std::move(*id), offer.ticket,
                                control::PendingStage::waiting);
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
        draft_->choice_token = std::move(*confirm);
        draft_->cancel_token = std::move(*cancel);
        return {HumanResetOffered{draft_->request, offer.sequence, draft_->choice_token,
                                  draft_->cancel_token, offer.clear_personal}};
    }
    using ResetApproval = std::variant<DialogueResetInput, HumanRefused, HumanFailed>;
    ResetApproval reset_approval(std::vector<std::string> args) {
        if (args.size() != 2)
            return HumanRefused{HumanRefusal::unknown_command};
        for (auto& ch : args[0])
            if (ch >= 'A' && ch <= 'Z')
                ch = static_cast<char>(ch + ('a' - 'A'));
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
        return DialogueResetInput{permit.ticket, std::move(permit.request),
                                  identity_->archive_timezone(), permit.clear_personal};
    }
    HumanReply reset_control(DialogueOwner& owner, DialogueJoiner& joiner,
                             std::vector<std::string> args) {
        if (auto code = discard(DraftKind::selection); code != control::PendingCode::ok)
            return pending_failure(code);
        if (auto clear_personal = reset_offer_scope(args)) {
            auto offered = reset_offer_result(owner.offer_reset(*clear_personal));
            if (offered.discard)
                if (auto cleanup = clear_reset(owner))
                    return HumanFailed{HumanError::reset_prepare, {}, std::move(cleanup)};
            return std::move(offered.reply);
        }
        auto approved = reset_approval(std::move(args));
        if (auto* failure = std::get_if<HumanFailed>(&approved))
            return std::move(*failure);
        if (auto* refused = std::get_if<HumanRefused>(&approved))
            return std::move(*refused);
        // Validate the next cold prompt before accepting a destructive context
        // change. A warm epoch may still use its existing committed profile.
        auto profile = identity_->read(joiner);
        if (!profile) {
            if (auto cleanup = clear_reset(owner))
                return HumanFailed{HumanError::reset_prepare, {}, std::move(cleanup)};
            return HumanRefused{HumanRefusal::identity_profile};
        }
        auto submitted = owner.reset(std::get<DialogueResetInput>(std::move(approved)));
        if (auto* rejected = std::get_if<DialogueFault>(&submitted))
            return HumanResetRefused{std::move(*rejected)};
        return reset_result(joiner.finish(owner, std::move(submitted)), std::move(*profile));
    }
    HumanReply reset_result(std::optional<DialogueStep> step, identity::PromptText profile) {
        if (!step)
            return HumanFailed{HumanError::reset_wait};
        if (auto* rejected = std::get_if<DialogueFault>(&*step))
            return HumanFailed{HumanError::reset_wait, {}, std::move(*rejected)};
        auto* report = std::get_if<DialogueResetReport>(&*step);
        if (!report)
            return HumanFailed{HumanError::reset_wait};
        if (report->ready && (report->published || report->already_empty))
            identity_->install_reset(std::move(profile));
        return std::move(*report);
    }

    HumanReply confirm(DialogueOwner& owner, DialogueJoiner& joiner, std::string now) {
        auto facts = accept_selection();
        if (facts.code == control::PendingCode::missing)
            return HumanRefused{HumanRefusal::no_confirmation};
        if (facts.code != control::PendingCode::ok)
            return pending_failure(facts.code);
        DialogueConfirmSelection confirmed{draft_->ticket, std::move(now)};
        if (facts.stage == control::PendingStage::confirm) {
            auto id = identifier();
            if (!id)
                return HumanFailed{HumanError::handoff_prepare};
            std::optional<std::vector<prompt::EpochContribution>> successor;
            if (identity_->persisted()) {
                auto profile = identity_->read(joiner);
                if (!profile) {
                    if (auto code = discard(DraftKind::selection); code != control::PendingCode::ok)
                        return pending_failure(code);
                    return HumanRefused{HumanRefusal::identity_profile};
                }
                successor = persisted_authors(*profile);
            }
            confirmed.handoff.emplace(
                DialogueHandoffOptions{std::move(*id), identity_->archive_timezone(),
                                       options_.compact_ms, std::move(successor), options_.review});
        }
        if (auto code = consume_draft(DraftKind::selection); code != control::PendingCode::ok)
            return pending_failure(code);
        return selection_result(joiner.finish(owner, owner.control(std::move(confirmed))));
    }

    HumanReply selection_result(std::optional<DialogueStep> step) {
        if (!step)
            return HumanFailed{HumanError::selection_wait};
        if (auto* report = std::get_if<DialogueHandoffReport>(&*step)) {
            if (report->compact && compact_complete(*report->compact))
                identity_->retire_cold();
            return std::move(*report);
        }
        auto* returned = std::get_if<DialogueControlReceipt>(&*step);
        auto* selected =
            returned ? std::get_if<m::HostSelectionReceipt>(&returned->value) : nullptr;
        if (!selected || selected->code != m::HostSelectionCode::ok ||
            !selected->settings_committed || !selected->published || !selected->setting.view ||
            !selected->setting.storage ||
            selected->setting.storage.extent != m::settings::Extent::committed) {
            HumanControlEvidence evidence;
            if (returned)
                evidence.receipt.emplace(std::move(*returned));
            if (auto* fault = std::get_if<DialogueFault>(&*step))
                evidence.fault.emplace(std::move(*fault));
            return HumanFailed{HumanError::selection_commit, std::move(evidence)};
        }
        return std::move(*selected);
    }

    HumanReply compact(DialogueOwner& owner, DialogueJoiner& joiner, std::string now,
                       std::string timezone) {
        auto id = identifier();
        if (!id)
            return HumanFailed{HumanError::compact_prepare};
        auto profile = identity_->read(joiner);
        if (!profile)
            return HumanRefused{HumanRefusal::identity_profile};
        std::optional<std::vector<prompt::EpochContribution>> successor;
        if (identity_->persisted())
            successor = persisted_authors(*profile);
        return compact_result(joiner.finish(
            owner, owner.compact({std::move(*id), std::move(now), std::move(timezone), generation_,
                                  policy(), limits(), options_.compact_ms, std::move(successor),
                                  options_.review})));
    }
    HumanReply compact_result(std::optional<DialogueStep> step) {
        if (!step)
            return HumanFailed{HumanError::compact_wait};
        if (auto* refused = std::get_if<DialogueFault>(&*step))
            return HumanCompactRefused{std::move(*refused)};
        if (auto* done = std::get_if<DialogueCompactReport>(&*step)) {
            if (compact_complete(*done))
                identity_->retire_cold();
            return std::move(*done);
        }
        return HumanFailed{HumanError::compact_result};
    }

    HumanReply think(DialogueOwner& owner, DialogueJoiner& joiner, std::string now,
                     std::vector<std::string> args) {
        return catalogue_exchange(
            owner, joiner,
            args.empty() ? human_current_effort(generation_, std::move(now))
                         : human_commit_effort(generation_, std::move(args[0]), std::move(now)));
    }

    HumanReply model_control(DialogueOwner& owner, DialogueJoiner& joiner, std::string now,
                             std::vector<std::string> args) {
        if (args.empty())
            return catalogue_exchange(owner, joiner, human_catalogue_view(generation_));
        if (args.size() == 1)
            return catalogue_exchange(
                owner, joiner,
                human_target_effort(generation_, std::move(args[0]), std::move(now)));
        auto endpoint = std::move(args[0]);
        auto exchange =
            control(owner, joiner, m::HostCatalogueRouteQuery{generation_, endpoint, false});
        auto work = switch_payload(std::move(endpoint), std::move(args[1]), std::move(exchange),
                                   owner.epoch());
        if (auto* failed = std::get_if<HumanFailed>(&work))
            return std::move(*failed);
        if (auto* refused = std::get_if<HumanRefused>(&work))
            return std::move(*refused);
        return switch_result(
            control(owner, joiner, std::get<DialogueSwitchRequest>(std::move(work))));
    }

    using EpochResult = std::variant<prompt::EpochObservation, DialogueFault>;
    using SwitchPayload = std::variant<DialogueSwitchRequest, HumanRefused, HumanFailed>;
    SwitchPayload switch_payload(std::string endpoint, std::string level,
                                 HumanControlEvidence exchange, EpochResult observed) {
        auto* route = receipt<m::HostCatalogueBindingReceipt>(exchange);
        auto* epoch = std::get_if<prompt::EpochObservation>(&observed);
        if (!epoch)
            return HumanFailed{HumanError::epoch, std::move(exchange)};
        if (!route || route->code != m::HostCatalogCode::ok || !route->binding ||
            route->binding->endpoint != endpoint)
            return HumanRefused{HumanRefusal::unknown_endpoint, std::move(exchange)};
        auto target = std::move(*route->binding);
        std::optional<ir::MessageBatch> fixed;
        if (epoch->cold()) {
            fixed = fixed_prompt(epoch->epoch, next_authors(configured_authors(true)));
            if (!fixed)
                return HumanFailed{HumanError::fixed_prompt};
        }
        return DialogueSwitchRequest{std::move(target.endpoint),
                                     std::move(level),
                                     std::move(target.digest),
                                     generation_,
                                     policy(),
                                     surface(true),
                                     limits(),
                                     std::move(fixed)};
    }
    HumanReply switch_result(HumanControlEvidence exchange, bool model_menu = false) {
        auto* assessed = receipt<m::HostCatalogueSwitchReceipt>(exchange);
        if (!assessed || assessed->admission.code != m::HostCatalogCode::ok ||
            !assessed->admission.storage ||
            assessed->admission.result.decision.code != m::policy::Code::ok ||
            !assessed->admission.replay_pin || !assessed->assessment ||
            assessed->assessment->code != m::budget::Code::ok)
            return HumanRefused{HumanRefusal::switch_advice, std::move(exchange)};
        auto& result = *exchange.receipt;
        if (result.confirmation_refusal) {
            exchange.fault = std::move(result.confirmation_refusal);
            return HumanRefused{HumanRefusal::switch_advice, std::move(exchange)};
        }
        if (!result.target)
            return HumanRefused{HumanRefusal::switch_advice, std::move(exchange)};
        const bool available = result.confirmable || result.compact_confirmable;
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
                back_token = std::move(*back);
            }
            card = HumanModelChoice{"model_switch_" + *id, std::move(*token)};
            auto code = publish(DraftKind::selection, card->identity, result.ticket,
                                result.compact_confirmable ? control::PendingStage::confirm
                                                           : control::PendingStage::think,
                                card->token);
            if (code != control::PendingCode::ok)
                return pending_failure(code);
            draft_->cancel_token = back_token;
        }
        auto direct = result.confirmable && available;
        auto compact = result.compact_confirmable && available;
        return HumanAdvice{std::move(result), direct, compact, std::move(card),
                           std::move(back_token)};
    }

  public:
    explicit Impl(HumanSessionOptions options) : options_(std::move(options)) {}
    bool configure_identity(std::string database, std::optional<std::string> fixture) {
        if (!on_owner() || phase_.state() != S::Fresh)
            return false;
        auto candidate = std::make_unique<IdentitySource>();
        if (!candidate->configure(std::move(database), std::move(fixture)))
            return false;
        if (!phase_.dispatch<E::Configure>())
            return false;
        identity_ = std::move(candidate);
        return true;
    }
    bool initialize_identity(bool cold, IdentityReceiptJoiner& joiner) {
        return on_owner() && phase_.state() == S::Prepared && identity_ &&
               identity_->initialize(cold, joiner) && phase_.dispatch<E::Initialize>();
    }
    bool configure_refresh(std::unique_ptr<HumanModelRefreshSource> source) {
        if (!on_owner() || phase_.state() != S::Initialized || refresh_source_ || !source)
            return false;
        refresh_source_ = std::move(source);
        return true;
    }
    bool activate(std::uint64_t generation) {
        if (!on_owner() || phase_.state() != S::Initialized || !generation ||
            !options_.request_ms || !options_.compact_ms || !options_.fallback_output)
            return false;
        using K = control::RouteKind;
        std::array<control::Contribution, command_domains.size()> by_domain{};
        for (std::size_t i = 0; i < by_domain.size(); ++i)
            by_domain[i].owner = command_domains[i];
        for (auto declaration : human_commands) {
            if (!selected_command(declaration.command, options_))
                continue;
            auto slot = static_cast<std::uint64_t>(declaration.command);
            auto& routes = by_domain[domain_index(declaration.domain)].routes;
            routes.push_back({K::command, std::string(declaration.name), slot});
            for (auto alias : declaration.aliases)
                if (!alias.empty())
                    routes.push_back({K::command, std::string(alias), slot});
        }
        // Built-in panel handling uses typed choices. Preserve the independent
        // legacy interaction namespace when adding replaceable plugin parsers.
        constexpr std::pair<Command, std::string_view> builtins[] = {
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
        for (auto [command, key] : builtins) {
            auto slot = static_cast<std::size_t>(command);
            by_domain[domain_index(command_slots[slot]->domain)].routes.push_back(
                {K::interaction, std::string(key), slot});
        }
        std::vector<control::Contribution> contributions;
        std::vector<std::size_t> domains;
        for (std::size_t i = 0; i < by_domain.size(); ++i)
            if (!by_domain[i].routes.empty()) {
                domains.push_back(i);
                contributions.push_back(std::move(by_domain[i]));
            }
        auto mounted = routes_.install_batch(std::move(contributions));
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
        for (auto const& [mount, _] : plugin_commands_)
            mounted.push_back({mount});
        if (!mounted.empty()) {
            if (routes_.withdraw_batch(std::move(mounted)).code != execution::GateCode::ok)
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
        generation_ = scope_ = 0;
        identity_.reset();
        refresh_source_.reset();
        return resident_phase_.dispatch<RE::Close>() && phase_.dispatch<E::Close>();
    }
    ConfigurationReply configuration(ConfigurationQuery query,
                                     IdentityReceiptJoiner& joiner) override {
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
    ConfigurationReply cache_configuration(m::cache_configuration::Patch,
                                           DialogueJoiner&) override {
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
        auto* route = receipt<m::HostCatalogueBindingReceipt>(exchange);
        if (!route || route->code != m::HostCatalogCode::ok)
            return HumanFailed{HumanError::turn_prepare, std::move(exchange)};
        if (!route->binding)
            return HumanRefused{HumanRefusal::no_active_model, std::move(exchange)};
        if (auto* failure = std::get_if<DialogueFault>(&observed))
            return HumanFailed{HumanError::turn_prepare, std::move(exchange), std::move(*failure)};
        auto epoch = std::get<prompt::EpochObservation>(std::move(observed));
        auto binding = std::move(*route->binding);
        auto cold =
            epoch.cold() ? configured_authors(true) : std::vector<prompt::EpochContribution>{};
        return PreparedText{{{std::move(binding.endpoint),
                              std::move(binding.digest),
                              generation_,
                              policy(),
                              {},
                              false,
                              {}},
                             surface(),
                             limits(),
                             std::move(cold),
                             configured_authors(false),
                             options_.request_ms,
                             options_.stream && route->supports_streaming,
                             options_.compact_ms,
                             identity_->archive_timezone(),
                             options_.review,
                             {},
                             false,
                             identity_->persisted()},
                            std::move(epoch)};
    }
    PreparedTextResult prepare_text(DialogueOwner& owner, DialogueJoiner& joiner, bool transient) {
        auto exchange = control(owner, joiner, m::HostCatalogueRouteQuery{generation_, {}, false});
        return text_from_route(std::move(exchange), transient ? owner.side_epoch() : owner.epoch());
    }
    AutoProfileResult auto_profile(AutoProfileInput input) {
        if (!on_owner() || phase_.state() != S::Ready || !identity_)
            return DialogueFault{DialogueCode::busy};
        auto reply = std::holds_alternative<IdentityPromptRead>(input)
                         ? identity_->begin_prompt()
                         : identity_->resume_prompt(std::get<IdentityPromptWake>(input));
        if (auto* wait = std::get_if<IdentityPromptWait>(&reply))
            return *wait;
        if (auto* profile = std::get_if<identity::PromptText>(&reply))
            return identity_->persisted() ? persisted_authors(*profile)
                                          : IdentitySource::contributions(*profile, true);
        auto error = std::get<HumanIdentityEvidence>(std::move(reply));
        return error.transport && !error.transport->ok()
                   ? DialogueFault{DialogueCode::storage, *error.transport}
                   : DialogueFault{DialogueCode::prompt};
    }
    HumanTextRecipe prepare_text_recipe(DialogueOwner& owner, DialogueJoiner& joiner) {
        if (!on_owner() || phase_.state() != S::Ready || !generation_)
            return HumanFailed{HumanError::not_ready};
        auto value = prepare_text(owner, joiner, false);
        if (auto* failure = std::get_if<HumanFailed>(&value))
            return std::move(*failure);
        if (auto* refused = std::get_if<HumanRefused>(&value))
            return std::move(*refused);
        return std::move(std::get<PreparedText>(value).recipe);
    }
    HumanReply run_text(DialogueOwner& owner, DialogueJoiner& joiner, std::string text,
                        std::string now, bool transient) {
        auto value = prepare_text(owner, joiner, transient);
        if (auto* failure = std::get_if<HumanFailed>(&value))
            return std::move(*failure);
        if (auto* refusal = std::get_if<HumanRefused>(&value))
            return std::move(*refusal);
        auto prepared = std::get<PreparedText>(std::move(value));
        auto epoch = std::move(prepared.epoch);
        auto& authored = prepared.recipe;
        BoundText recipe(std::move(authored.policy), std::move(authored.surface), authored.limits,
                         std::move(authored.cold), std::move(authored.warm), authored.timeout_ms,
                         authored.stream, scope_);
        auto opening =
            recipe.open(owner, std::move(epoch), std::move(text), std::move(now), transient);
        if (auto* failure = std::get_if<HumanFailed>(&opening))
            return std::move(*failure);
        if (auto* refusal = std::get_if<HumanRefused>(&opening))
            return std::move(*refusal);
        auto initial = std::get<DialogueStep>(std::move(opening));
        auto step = transient ? joiner.finish(owner, std::move(initial))
                              : joiner.finish_text(owner, std::move(initial), recipe);
        auto reply = human_text_result(std::move(step));
        if (auto* result = std::get_if<DialogueTurn>(&reply);
            result && result->response && result->memory_closed && result->checkpoint &&
            !result->failure && !result->cleanup && !result->persistence)
            identity_->retire_cold();
        return reply;
    }
    HumanResidentReply resident_finish(HumanReply result,
                                       DialogueRecipeChange change = KeepDialogueRecipe{},
                                       std::optional<HumanReply> followup = {},
                                       std::optional<Fault> transport = {},
                                       std::optional<std::uint64_t> generation = {}) {
        if (resident_phase_.state() != RS::Idle && !resident_phase_.dispatch<RE::Finish>())
            return {HumanFailed{HumanError::not_ready}, DropDialogueRecipe{}};
        if (!phase_.dispatch<E::Finish>())
            return {HumanFailed{HumanError::not_ready}, DropDialogueRecipe{}};
        return {std::move(result), std::move(change), std::move(followup), std::move(transport),
                generation};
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
    HumanReply command_catalogue(bool public_panel = false) {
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
            auto found = std::ranges::find_if(snapshot.rows, [=](auto const& row) {
                return row.mount == mount && row.slot == slot;
            });
            if (found == snapshot.rows.end())
                return HumanFailed{HumanError::not_ready};
            auto& route = *found;
            std::vector<std::string> aliases;
            for (auto alias : declaration.aliases)
                if (!alias.empty())
                    aliases.emplace_back(alias);
            auto kind = bound_command({execution::GateCode::ok, route.mount, route.slot});
            if (kind != declaration.command || route.name != declaration.name ||
                route.aliases != aliases)
                return HumanFailed{HumanError::not_ready};
            catalog.commands.push_back({std::move(route.name), std::string(declaration.usage),
                                        std::string(declaration.description),
                                        declaration.public_menu});
            ++admitted;
        }
        for (auto const& route : snapshot.rows) {
            auto found = plugin_commands_.find(route.mount);
            if (found == plugin_commands_.end())
                continue;
            auto const& commands = found->second.declarations;
            auto command = std::ranges::find(commands, route.slot, &PluginCommandDeclaration::slot);
            if (command == commands.end() || command->info.name != route.name ||
                command->aliases != route.aliases)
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
            std::erase_if(catalog.commands, [](auto const& row) { return !row.public_menu; });
            auto next = catalog.commands.begin();
            for (auto kind : order) {
                auto found = std::ranges::find(next, catalog.commands.end(),
                                               command_slots[static_cast<std::size_t>(kind)]->name,
                                               &HumanCommandInfo::name);
                if (found == catalog.commands.end())
                    continue;
                std::rotate(next, found, found + 1);
                if (kind == Command::model)
                    next->usage = "/model [endpoint_id]";
                if (kind == Command::think)
                    next->usage = "/think [level]";
                if (kind == Command::reset || kind == Command::compact)
                    next->usage = "/" + next->name;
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
        for (auto& row : catalogue->commands)
            if (row.public_menu) {
                auto description = control::trim(std::move(row.description));
                if (!description.empty())
                    result.entries.push_back({std::move(row.name), std::move(description)});
            }
        return result;
    }
    HumanPanelSelection select_panel(HumanMenuChoice input, std::uint64_t scope) {
        if (!on_owner() || phase_.state() != S::Ready || !generation_)
            return HumanFailed{HumanError::not_ready};
        if (input.kind != HumanMenuKind::panel)
            return HumanRefused{HumanRefusal::no_confirmation};
        auto identity = input.identity;
        auto selected = select_menu(std::move(input), scope);
        if (auto* failed = std::get_if<HumanFailed>(&selected))
            return std::move(*failed);
        if (auto* refused = std::get_if<HumanRefused>(&selected))
            return std::move(*refused);
        auto* action = std::get_if<MenuAction>(&selected);
        if (!action)
            return HumanFailed{HumanError::pending_control};
        if (auto* call = std::get_if<PluginCommandCall>(action)) {
            if (call->interaction_slot)
                call->interaction_id = std::move(identity);
            if (!admits_plugin_command(*call))
                return HumanRefused{HumanRefusal::no_confirmation};
            return HumanControlPlan{HumanControlRoute::plugin, "/" + call->name, std::move(*call)};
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
            command.arguments.push_back(std::move(panel->argument));
        }
        return command_plan(std::move(command), panel->command);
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
            return {HumanControlRoute::ordinary, std::move(text)};
        auto command = control::lex_command(std::move(text));
        auto pin = routes_.resolve({control::RouteKind::command, command.name});
        if (pin.code == execution::GateCode::ok) {
            auto it = plugin_commands_.find(pin.mount);
            if (it != plugin_commands_.end()) {
                auto const& group = it->second;
                auto item = std::ranges::find(group.declarations, pin.slot,
                                              &PluginCommandDeclaration::slot);
                if (item == group.declarations.end())
                    return {HumanControlRoute::unavailable, {}};
                return {HumanControlRoute::plugin, std::move(command.raw),
                        PluginCommandCall{group.owner, item->info.name, pin.mount,
                                          group.binding_generation, pin.slot,
                                          std::move(command.arguments)}};
            }
        }
        auto kind = bound_command(pin);
        return command_plan(std::move(command), kind);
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
        DialogueCompactInput work{
            std::move(*id),  std::move(*now),  identity_->archive_timezone(), generation_,
            policy(),        limits(),         options_.compact_ms,           {},
            options_.review, std::move(permit)};
        if (!resident_phase_.dispatch<RE::ProfileQuery>())
            return resident_finish(HumanFailed{HumanError::not_ready});
        return HumanResidentQuery{IdentityPromptRead{}, HumanProfileRead{std::move(work), {}}};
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
            if (!line.text.empty() || !line.capabilities.model_menu ||
                choice->kind != HumanMenuKind::model)
                return resident_finish(HumanRefused{HumanRefusal::no_confirmation});
            auto selected = select_menu(std::move(*choice), line.scope);
            if (auto* refused = std::get_if<HumanRefused>(&selected))
                return resident_finish(std::move(*refused));
            if (auto* failed = std::get_if<HumanFailed>(&selected))
                return resident_finish(std::move(*failed));
            selected_menu = std::get<MenuAction>(std::move(selected));
        }
        if (auto* choice = std::get_if<HumanResetChoice>(&line.choice)) {
            if (!line.text.empty() || !line.capabilities.reset_confirmation ||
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
            line.text = "/reset confirm " + draft_->request;
        }
        if (auto* choice = std::get_if<HumanModelChoice>(&line.choice)) {
            if (!line.text.empty() || !line.capabilities.model_confirmation ||
                line.scope != scope_ || !draft_ || draft_->kind != DraftKind::selection ||
                draft_->request != choice->identity || choice->token.empty())
                return resident_finish(HumanRefused{HumanRefusal::no_confirmation});
            if (choice->token == draft_->choice_token)
                line.text = "/confirm";
            else if (line.capabilities.model_menu && choice->token == draft_->cancel_token) {
                // Retire the exact switch permit before requesting a new catalogue.
                if (auto code = discard(DraftKind::selection); code != control::PendingCode::ok)
                    return resident_finish(pending_failure(code));
                selected_menu = MenuBackToModels{};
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
                menu_effort_endpoint = effort->endpoint;
        std::optional<std::string> active_menu_endpoint;
        if (selected_menu)
            if (auto* endpoint = std::get_if<MenuEndpoint>(&*selected_menu);
                endpoint && endpoint->active)
                active_menu_endpoint = endpoint->endpoint;
        auto command = selected_menu ? menu_command(std::move(*selected_menu))
                                     : control::lex_command(std::move(line.text));
        auto pin = routes_.resolve({control::RouteKind::command, std::move(command.name)});
        auto kind = bound_command(pin);
        if (kind == Command::reset) {
            if (auto code = discard(DraftKind::selection); code != control::PendingCode::ok)
                return resident_finish(pending_failure(code));
            if (auto clear_personal = reset_offer_scope(command.arguments)) {
                if (!resident_phase_.dispatch<RE::ResetOfferQuery>())
                    return resident_finish(HumanFailed{HumanError::not_ready});
                // A new human scope (or intervening command, or scope change between
                // /reset and /reset all) must never renew an old domain reset permit.
                bool fresh = !draft_ || draft_->kind != DraftKind::reset ||
                             draft_->clear_personal != *clear_personal;
                return HumanResidentQuery{ResetOfferRequest{fresh, *clear_personal},
                                          HumanResetOfferCompletion{}};
            }
            auto approved = reset_approval(std::move(command.arguments));
            if (auto* failed = std::get_if<HumanFailed>(&approved))
                return resident_finish(std::move(*failed));
            if (auto* refused = std::get_if<HumanRefused>(&approved))
                return resident_finish(std::move(*refused));
            if (!resident_phase_.dispatch<RE::ProfileQuery>())
                return resident_finish(HumanFailed{HumanError::not_ready});
            return HumanResidentQuery{
                IdentityPromptRead{},
                HumanProfileRead{std::get<DialogueResetInput>(std::move(approved)), {}}};
        }
        if (auto code = discard(DraftKind::reset); code != control::PendingCode::ok)
            return resident_finish(pending_failure(code));
        if (kind == Command::confirm && command.arguments.empty()) {
            auto facts = accept_selection();
            if (facts.code == control::PendingCode::missing)
                return resident_finish(HumanRefused{HumanRefusal::no_confirmation});
            if (facts.code != control::PendingCode::ok)
                return resident_finish(pending_failure(facts.code));
            DialogueConfirmSelection confirmed{draft_->ticket, std::move(*now)};
            if (facts.stage == control::PendingStage::confirm) {
                auto id = identifier();
                if (!id)
                    return resident_finish(HumanFailed{HumanError::handoff_prepare});
                confirmed.handoff.emplace(DialogueHandoffOptions{std::move(*id),
                                                                 identity_->archive_timezone(),
                                                                 options_.compact_ms,
                                                                 {},
                                                                 options_.review});
                if (!resident_phase_.dispatch<RE::ProfileQuery>())
                    return resident_finish(HumanFailed{HumanError::not_ready});
                // The producer starts only after the effect port reserves the
                // entire control. The exact human permit survives this read.
                return HumanResidentQuery{IdentityPromptRead{},
                                          HumanProfileRead{std::move(confirmed), {}}};
            }
            if (auto code = consume_draft(DraftKind::selection); code != control::PendingCode::ok)
                return resident_finish(pending_failure(code));
            if (!resident_phase_.dispatch<RE::ConfirmQuery>())
                return resident_finish(HumanFailed{HumanError::not_ready});
            return HumanResidentQuery{std::move(confirmed), HumanSwitchConfirm{}};
        }
        if (auto code = discard_all(); code != control::PendingCode::ok)
            return resident_finish(pending_failure(code));
        auto& args = command.arguments;
        if (kind == Command::control && args.empty()) {
            auto reply = command_catalogue(line.capabilities.control_panel);
            if (!line.capabilities.control_panel)
                return resident_finish(std::move(reply));
            auto card = publish_panel(reply);
            if (auto* failed = std::get_if<HumanFailed>(&card))
                return resident_finish(std::move(*failed));
            auto result = resident_finish(std::move(reply));
            result.menu = std::get<std::optional<HumanMenuCard>>(std::move(card));
            return result;
        }
        if (kind == Command::log) {
            if (auto request = log_request(std::move(args))) {
                if (request->setting || !line.capabilities.control_panel)
                    return resident_finish(*request);
                auto card = publish_choices(HumanMenuKind::panel,
                                            {{"Start logging", PanelCommand{Command::log, "start"}},
                                             {"Stop logging", PanelCommand{Command::log, "end"}},
                                             {"Back", PanelCommand{Command::control}}});
                if (auto* failed = std::get_if<HumanFailed>(&card))
                    return resident_finish(std::move(*failed));
                auto result = resident_finish(*request);
                result.menu = std::get<std::optional<HumanMenuCard>>(std::move(card));
                return result;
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
            auto timezone = args.empty() ? identity_->archive_timezone() : std::move(args[0]);
            auto work = DialogueCompactInput{
                std::move(*id), std::move(*now), std::move(timezone), generation_,
                policy(),       limits(),        options_.compact_ms, {},
                options_.review};
            if (!resident_phase_.dispatch<RE::ProfileQuery>())
                return resident_finish(HumanFailed{HumanError::not_ready});
            return HumanResidentQuery{IdentityPromptRead{}, HumanProfileRead{std::move(work), {}}};
        }
        std::optional<HumanCatalogueOperation> work;
        if (kind == Command::cache_policy) {
            work = human_cache_policy(std::move(args), std::move(*now));
            if (!work)
                return resident_finish(HumanRefused{HumanRefusal::cache_policy_usage});
        } else if (kind == Command::model && args.empty())
            work = human_catalogue_view(generation_);
        else if (kind == Command::model && args.size() == 1 && args[0] != "refresh")
            work = human_target_effort(generation_, std::move(args[0]), std::move(*now));
        else if (kind == Command::think && args.empty())
            work = human_current_effort(generation_, std::move(*now));
        else if (kind == Command::think && args.size() == 1)
            work = human_commit_effort(generation_, std::move(args[0]), std::move(*now));
        else if (kind == Command::model && args.size() == 2) {
            if (!resident_phase_.dispatch<RE::SwitchQuery>())
                return resident_finish(HumanFailed{HumanError::not_ready});
            auto endpoint = args[0];
            return HumanResidentQuery{
                m::HostCatalogueRouteQuery{generation_, std::move(args[0]), false},
                HumanSwitchRoute{std::move(endpoint), std::move(args[1]),
                                 line.capabilities.model_menu}};
        }
        if (work) {
            work->expected.model_menu = kind == Command::cache_policy
                                            ? line.capabilities.control_panel
                                            : line.capabilities.model_menu;
            if (active_menu_endpoint)
                work->expected.endpoint = std::move(*active_menu_endpoint);
            if (menu_effort_endpoint)
                if (auto* effort = std::get_if<m::HostCatalogueEffortCommit>(&work->input))
                    effort->endpoint = std::move(menu_effort_endpoint);
            if (!resident_phase_.dispatch<RE::CatalogueQuery>())
                return resident_finish(HumanFailed{HumanError::not_ready});
            return HumanResidentQuery{std::move(work->input), std::move(work->expected)};
        }
        return resident_finish(HumanRefused{HumanRefusal::unknown_command});
    }
    HumanResidentStep resume_resident_control(HumanResidentContinuation continuation,
                                              CatalogueControlResult result,
                                              DialogueEpochResult observed) {
        if (!on_owner() || phase_.state() != S::Consuming)
            return HumanResidentReply{HumanFailed{HumanError::not_ready}, DropDialogueRecipe{}};
        auto expected = std::visit(
            [](auto const& value) {
                using T = std::decay_t<decltype(value)>;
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
            },
            continuation);
        if (resident_phase_.state() != expected)
            return resident_finish(HumanFailed{HumanError::not_ready}, DropDialogueRecipe{});
        if (std::holds_alternative<HumanRefreshReadCompletion>(continuation)) {
            if (auto* fault = std::get_if<Fault>(&result))
                return resident_finish(
                    HumanRefreshSourceRefused{HumanRefreshSourceError::unavailable},
                    KeepDialogueRecipe{}, {}, std::move(*fault));
            auto* source = std::get_if<RefreshSourceObserved>(&result);
            if (!source)
                return resident_finish(HumanFailed{HumanError::refresh_wait});
            if (auto* refused = std::get_if<HumanRefreshSourceError>(&source->value))
                return resident_finish(HumanRefreshSourceRefused{*refused});
            if (!resident_phase_.dispatch<RE::RefreshSourceRead>())
                return resident_finish(HumanFailed{HumanError::not_ready});
            return HumanResidentQuery{
                DialogueCatalogueRefreshRequest{
                    {generation_, std::get<m::HostEndpointPolicyQuery>(std::move(source->value))}},
                HumanRefreshCommitCompletion{}};
        }
        if (std::holds_alternative<HumanResetOfferCompletion>(continuation)) {
            auto* offered = std::get_if<ResetOfferObserved>(&result);
            if (!offered)
                return resident_finish(HumanFailed{HumanError::reset_prepare});
            auto presented = reset_offer_result(std::move(offered->value));
            if (!presented.discard)
                return resident_finish(std::move(presented.reply));
            if (!resident_phase_.dispatch<RE::DiscardReset>())
                return resident_finish(HumanFailed{HumanError::not_ready});
            return HumanResidentQuery{ResetDiscardRequest{},
                                      HumanResetCleanup{std::move(presented.reply)}};
        }
        if (auto* cleanup = std::get_if<HumanResetCleanup>(&continuation)) {
            auto* cleared = std::get_if<ResetDiscarded>(&result);
            if (!cleared)
                return resident_finish(HumanFailed{HumanError::reset_prepare});
            if (cleared->failure) {
                auto failure =
                    HumanFailed{HumanError::reset_prepare, {}, std::move(cleared->failure)};
                if (std::holds_alternative<HumanResetCancelled>(cleanup->reply))
                    return resident_finish(std::move(failure));
                return resident_finish(std::move(cleanup->reply), KeepDialogueRecipe{},
                                       std::move(failure));
            }
            return resident_finish(std::move(cleanup->reply));
        }
        if (auto* profile = std::get_if<HumanProfileRead>(&continuation)) {
            auto resume = [&]() {
                if (profile->waiting) {
                    if (auto* wake = std::get_if<IdentityPromptWake>(&result);
                        wake && *profile->waiting == wake->wait)
                        return identity_->resume_prompt(*wake);
                    // A mismatched wake may not claim the receipt. Join the actual
                    // admitted read as an explicit watch failure before retiring it.
                    return identity_->resume_prompt({*profile->waiting, UV_EINVAL});
                }
                if (std::holds_alternative<IdentityPromptRead>(result))
                    return identity_->begin_prompt();
                return decltype(identity_->begin_prompt()){
                    HumanIdentityEvidence{persistence::Failure{persistence::Code::stale}}};
            };
            auto value = resume();
            if (auto* wait = std::get_if<IdentityPromptWait>(&value)) {
                profile->waiting = *wait;
                return HumanResidentQuery{*wait, std::move(*profile)};
            }
            auto* confirmation = std::get_if<DialogueConfirmSelection>(&profile->operation);
            auto* reset = std::get_if<DialogueResetInput>(&profile->operation);
            if (auto* failure = std::get_if<HumanIdentityEvidence>(&value)) {
                if (confirmation)
                    if (auto code = discard(DraftKind::selection); code != control::PendingCode::ok)
                        return resident_finish(pending_failure(code));
                auto refused =
                    HumanRefused{HumanRefusal::identity_profile, {}, std::move(*failure)};
                if (reset) {
                    if (!resident_phase_.dispatch<RE::DiscardReset>())
                        return resident_finish(HumanFailed{HumanError::not_ready});
                    return HumanResidentQuery{ResetDiscardRequest{},
                                              HumanResetCleanup{std::move(refused)}};
                }
                return resident_finish(std::move(refused));
            }
            if (reset) {
                if (!resident_phase_.dispatch<RE::ProfileReset>())
                    return resident_finish(HumanFailed{HumanError::not_ready});
                return HumanResidentQuery{
                    std::move(*reset),
                    HumanResetCompletion{std::get<identity::PromptText>(std::move(value))}};
            }
            std::optional<std::vector<prompt::EpochContribution>> next_authors;
            if (identity_->persisted())
                next_authors = persisted_authors(std::get<identity::PromptText>(value));
            if (confirmation) {
                if (!confirmation->handoff || !draft_ || draft_->ticket != confirmation->advice)
                    return resident_finish(HumanFailed{HumanError::handoff_prepare});
                confirmation->handoff->next_authors = std::move(next_authors);
                if (auto code = consume_draft(DraftKind::selection);
                    code != control::PendingCode::ok)
                    return resident_finish(pending_failure(code));
                if (!resident_phase_.dispatch<RE::ProfileConfirm>())
                    return resident_finish(HumanFailed{HumanError::not_ready});
                return HumanResidentQuery{std::move(*confirmation), HumanSwitchConfirm{}};
            }
            auto compact = std::get<DialogueCompactInput>(std::move(profile->operation));
            if (profile->hot_cancelled && compact.hot_compact) {
                // The identity read is physically joined before acknowledging
                // cancellation; no Compact operation has been admitted.
                DialogueCompactReport report;
                report.run = std::move(compact.run);
                report.ready = true;
                report.cancelled = true;
                return resident_finish(std::move(report));
            }
            compact.next_authors = std::move(next_authors);
            if (!resident_phase_.dispatch<RE::ProfileCompact>())
                return resident_finish(HumanFailed{HumanError::not_ready});
            return HumanResidentQuery{std::move(compact), HumanCompactCompletion{}};
        }
        if (auto* fault = std::get_if<Fault>(&result)) {
            bool selection = std::holds_alternative<HumanSwitchConfirm>(continuation);
            bool compaction = std::holds_alternative<HumanCompactCompletion>(continuation);
            bool reset = std::holds_alternative<HumanResetCompletion>(continuation);
            bool refresh = std::holds_alternative<HumanRefreshCommitCompletion>(continuation);
            if (auto* rebind = std::get_if<HumanRecipeRebind>(&continuation))
                return resident_finish(std::move(rebind->outcome), DropDialogueRecipe{},
                                       HumanFailed{HumanError::turn_prepare}, std::move(*fault),
                                       rebind->catalogue_generation);
            auto stage = selection    ? HumanError::selection_wait
                         : compaction ? HumanError::compact_wait
                         : reset      ? HumanError::reset_wait
                         : refresh    ? HumanError::refresh_wait
                                      : HumanError::catalogue_view;
            return resident_finish(HumanFailed{stage},
                                   selection || compaction || reset || refresh
                                       ? DialogueRecipeChange{DropDialogueRecipe{}}
                                       : DialogueRecipeChange{KeepDialogueRecipe{}},
                                   {}, std::move(*fault));
        }
        if (std::holds_alternative<HumanResetCompletion>(continuation))
            if (auto* refused = std::get_if<ResetAdmissionRefused>(&result))
                return resident_finish(HumanResetRefused{std::move(refused->failure)});
        if (!std::holds_alternative<DialogueStep>(result))
            return resident_finish(HumanFailed{HumanError::not_ready}, DropDialogueRecipe{});
        auto step = std::get<DialogueStep>(std::move(result));
        if (std::holds_alternative<HumanRefreshCommitCompletion>(continuation)) {
            auto previous = generation_;
            auto outcome = refresh_result(evidence(std::move(step)));
            std::optional<std::uint64_t> published;
            if (generation_ != previous)
                published = generation_;
            auto* observed = std::get_if<m::HostCatalogueRefreshReceipt>(&outcome);
            if (!observed)
                return resident_finish(std::move(outcome), DropDialogueRecipe{});
            if (!observed->ready) {
                return resident_finish(std::move(outcome),
                                       UnresolvedDialogueRecipe{DialogueCode::settings_unobserved},
                                       {}, {}, published);
            }
            if (!observed->published)
                return resident_finish(std::move(outcome));
            if (!published || !observed->selection ||
                observed->code != m::HostCatalogueRefreshCode::ok)
                return resident_finish(std::move(outcome),
                                       UnresolvedDialogueRecipe{DialogueCode::invariant}, {}, {},
                                       published);
            auto endpoint = observed->selection->active;
            bool absent = !endpoint;
            if (!resident_phase_.dispatch<RE::RefreshCommitted>())
                return resident_finish(std::move(outcome),
                                       UnresolvedDialogueRecipe{DialogueCode::invariant}, {}, {},
                                       published);
            return HumanResidentQuery{m::HostCatalogueRouteQuery{generation_, {}, false},
                                      HumanRecipeRebind{std::move(outcome), std::move(endpoint),
                                                        absent, absent, published}};
        }
        if (auto* reset = std::get_if<HumanResetCompletion>(&continuation)) {
            auto outcome = reset_result(std::move(step), std::move(reset->profile));
            if (auto* report = std::get_if<DialogueResetReport>(&outcome);
                report && report->ready && (report->published || report->already_empty)) {
                if (!resident_phase_.dispatch<RE::ResetCommitted>())
                    return resident_finish(std::move(outcome), DropDialogueRecipe{},
                                           HumanFailed{HumanError::turn_prepare});
                return HumanResidentQuery{m::HostCatalogueRouteQuery{generation_, {}, false},
                                          HumanRecipeRebind{std::move(outcome), {}, true}};
            }
            // A joined reset report with no ready graph is a real recovery
            // obligation, including a durable commit with failed reconciliation.
            // Preserve it separately from physical shutdown.
            if (auto* report = std::get_if<DialogueResetReport>(&outcome);
                report && !report->ready) {
                auto code = report->failure ? report->failure->code : DialogueCode::storage;
                return resident_finish(std::move(outcome), UnresolvedDialogueRecipe{code});
            }
            return resident_finish(std::move(outcome), DropDialogueRecipe{});
        }
        if (auto* expectation = std::get_if<HumanCatalogueExpectation>(&continuation)) {
            auto command = expectation->command;
            bool interactive = expectation->model_menu;
            bool from_models =
                command == HumanCatalogueCommand::current_effort && !expectation->endpoint.empty();
            auto reply = human_catalogue_reply(std::move(*expectation), std::move(step));
            if (interactive) {
                auto card = publish_menu(command, reply, from_models);
                if (auto* failed = std::get_if<HumanFailed>(&card))
                    return resident_finish(std::move(*failed));
                auto result = resident_finish(std::move(reply));
                result.menu = std::get<std::optional<HumanMenuCard>>(std::move(card));
                return result;
            }
            return resident_finish(std::move(reply));
        }
        if (auto* target = std::get_if<HumanSwitchRoute>(&continuation)) {
            auto prepared = switch_payload(std::move(target->endpoint), std::move(target->level),
                                           evidence(std::move(step)), std::move(observed));
            if (auto* failed = std::get_if<HumanFailed>(&prepared))
                return resident_finish(std::move(*failed));
            if (auto* refused = std::get_if<HumanRefused>(&prepared))
                return resident_finish(std::move(*refused));
            if (!resident_phase_.dispatch<RE::RouteBound>())
                return resident_finish(HumanFailed{HumanError::not_ready});
            return HumanResidentQuery{std::get<DialogueSwitchRequest>(std::move(prepared)),
                                      HumanSwitchAdvice{target->model_menu}};
        }
        if (auto* advice = std::get_if<HumanSwitchAdvice>(&continuation))
            return resident_finish(switch_result(evidence(std::move(step)), advice->model_menu));
        if (std::holds_alternative<HumanCompactCompletion>(continuation)) {
            auto outcome = compact_result(std::move(step));
            if (auto* report = std::get_if<DialogueCompactReport>(&outcome)) {
                if (compact_complete(*report)) {
                    if (!resident_phase_.dispatch<RE::CompactCommitted>())
                        return resident_finish(std::move(outcome), DropDialogueRecipe{},
                                               HumanFailed{HumanError::turn_prepare});
                    return HumanResidentQuery{m::HostCatalogueRouteQuery{generation_, {}, false},
                                              HumanRecipeRebind{std::move(outcome), {}}};
                }
                // If the owner reports a healthy, uninstalled candidate the
                // original epoch and recipe remain authoritative.
                bool preserve = report->ready && !report->installed && !report->cleanup;
                return resident_finish(std::move(outcome),
                                       preserve ? DialogueRecipeChange{KeepDialogueRecipe{}}
                                                : DialogueRecipeChange{DropDialogueRecipe{}});
            }
            bool refused = std::holds_alternative<HumanCompactRefused>(outcome);
            return resident_finish(std::move(outcome),
                                   refused ? DialogueRecipeChange{KeepDialogueRecipe{}}
                                           : DialogueRecipeChange{DropDialogueRecipe{}});
        }
        if (std::holds_alternative<HumanSwitchConfirm>(continuation)) {
            auto selected = selection_result(std::move(step));
            bool committed = std::holds_alternative<m::HostSelectionReceipt>(selected);
            if (auto* handoff = std::get_if<DialogueHandoffReport>(&selected))
                committed = handoff->ready && !handoff->failure && handoff->selection &&
                            handoff->selection->settings_committed &&
                            handoff->selection->published && handoff->selection->setting.view;
            if (committed) {
                if (!resident_phase_.dispatch<RE::SelectionCommitted>())
                    return resident_finish(std::move(selected), DropDialogueRecipe{},
                                           HumanFailed{HumanError::turn_prepare});
                auto* receipt = std::get_if<m::HostSelectionReceipt>(&selected);
                if (!receipt)
                    receipt = &*std::get<DialogueHandoffReport>(selected).selection;
                auto endpoint = receipt->setting.view->active;
                return HumanResidentQuery{
                    m::HostCatalogueRouteQuery{generation_, {}, false},
                    HumanRecipeRebind{std::move(selected), std::move(endpoint)}};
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
                    if (handoff->compact && compact_complete(*handoff->compact)) {
                        if (!resident_phase_.dispatch<RE::CompactCommitted>())
                            return resident_finish(std::move(selected), DropDialogueRecipe{},
                                                   HumanFailed{HumanError::turn_prepare});
                        return HumanResidentQuery{
                            m::HostCatalogueRouteQuery{generation_, {}, false},
                            HumanRecipeRebind{std::move(selected), {}}};
                    }
                    if (!handoff->compact ||
                        (handoff->compact->ready && !handoff->compact->installed &&
                         !handoff->compact->cleanup))
                        return resident_finish(std::move(selected));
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
                    change = KeepDialogueRecipe{};
            }
            return resident_finish(std::move(selected), std::move(change));
        }
        auto rebind = std::get<HumanRecipeRebind>(std::move(continuation));
        auto prepared = text_from_route(evidence(std::move(step)), std::move(observed));
        if (auto* failed = std::get_if<HumanFailed>(&prepared))
            return resident_finish(std::move(rebind.outcome), DropDialogueRecipe{},
                                   std::move(*failed), {}, rebind.catalogue_generation);
        if (auto* refused = std::get_if<HumanRefused>(&prepared)) {
            if (rebind.allow_absent && refused->reason == HumanRefusal::no_active_model)
                return resident_finish(std::move(rebind.outcome), NoSelectedDialogueRecipe{}, {},
                                       {}, rebind.catalogue_generation);
            return resident_finish(std::move(rebind.outcome), DropDialogueRecipe{},
                                   std::move(*refused), {}, rebind.catalogue_generation);
        }
        auto recipe = std::move(std::get<PreparedText>(prepared).recipe);
        if (rebind.require_absent ||
            (rebind.expected_endpoint && rebind.expected_endpoint != recipe.policy.endpoint))
            return resident_finish(std::move(rebind.outcome), DropDialogueRecipe{},
                                   HumanFailed{HumanError::turn_prepare}, {},
                                   rebind.catalogue_generation);
        return resident_finish(std::move(rebind.outcome), std::move(recipe), {}, {},
                               rebind.catalogue_generation);
    }
    std::uint64_t generation() const noexcept {
        return on_owner() ? generation_ : 0;
    }
    bool consuming() const noexcept {
        return on_owner() && phase_.state() == S::Consuming;
    }
    HumanReply consume(DialogueOwner& owner, DialogueJoiner& joiner, HumanLine input,
                       ConfigurationPort& configuration) {
        if (!on_owner() || !generation_ || phase_.state() != S::Ready ||
            !phase_.dispatch<E::Consume>())
            return HumanFailed{HumanError::not_ready};
        ConfigurationJoiner scoped(joiner, configuration);
        auto result = dispatch(owner, scoped, std::move(input));
        if (!phase_.dispatch<E::Finish>())
            std::terminate();
        return result;
    }

  private:
    HumanReply dispatch(DialogueOwner& owner, DialogueJoiner& joiner, HumanLine input) {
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
                    return HumanFailed{HumanError::reset_prepare, {}, std::move(cleanup)};
            scope_ = input.scope;
        }
        if (input.text.size() > 1024 * 1024 || !ir::valid_utf8(input.text) ||
            input.text.find('\0') != input.text.npos) {
            if (auto code = discard_all(); code != control::PendingCode::ok)
                return pending_failure(code);
            if (auto cleanup = clear_reset(owner))
                return HumanFailed{HumanError::reset_prepare, {}, std::move(cleanup)};
            return HumanFailed{HumanError::invalid_input};
        }
        if (input.text.empty())
            return HumanEmpty{};
        auto now = dialogue_timestamp();
        if (!now)
            return HumanFailed{HumanError::timestamp};
        if (control::slash_candidate(input.text, false)) {
            auto command = control::lex_command(std::move(input.text));
            auto& args = command.arguments;
            auto pin = routes_.resolve({control::RouteKind::command, std::move(command.name)});
            auto selected = bound_command(pin);
            if (!selected) {
                if (auto code = discard_all(); code != control::PendingCode::ok)
                    return pending_failure(code);
                if (auto cleanup = clear_reset(owner))
                    return HumanFailed{HumanError::reset_prepare, {}, std::move(cleanup)};
                return HumanRefused{HumanRefusal::unknown_command};
            }
            auto kind = *selected;
            if (kind == Command::reset)
                return reset_control(owner, joiner, std::move(args));
            if (auto code = discard(DraftKind::reset); code != control::PendingCode::ok)
                return pending_failure(code);
            if (auto cleanup = clear_reset(owner))
                return HumanFailed{HumanError::reset_prepare, {}, std::move(cleanup)};
            if (kind == Command::confirm && args.empty())
                return confirm(owner, joiner, std::move(*now));
            if (auto code = discard(DraftKind::selection); code != control::PendingCode::ok)
                return pending_failure(code);
            switch (kind) {
            case Command::btw: {
                if (auto text = side_question(std::move(command.raw)))
                    return run_text(owner, joiner, std::move(*text), std::move(*now), true);
                break;
            }
            case Command::log:
                if (auto request = log_request(std::move(args))) {
                    if (auto enabled = owner.prompt_log(request->setting))
                        return HumanLogState{*enabled};
                    return HumanFailed{HumanError::not_ready};
                }
                return HumanRefused{HumanRefusal::log_usage};
            case Command::control:
                if (args.empty()) {
                    return command_catalogue();
                }
                break;
            case Command::status:
                if (args.empty()) {
                    auto result = owner.status();
                    if (auto* error = std::get_if<DialogueFault>(&result))
                        return HumanFailed{HumanError::status, {}, std::move(*error)};
                    return std::get<DialogueStatus>(std::move(result));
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
                    return compact(owner, joiner, std::move(*now),
                                   args.empty() ? identity_->archive_timezone()
                                                : std::move(args[0]));
                break;
            case Command::cache_policy:
                if (auto work = human_cache_policy(std::move(args), std::move(*now)))
                    return catalogue_exchange(owner, joiner, std::move(*work));
                return HumanRefused{HumanRefusal::cache_policy_usage};
            case Command::think:
                if (args.size() <= 1)
                    return think(owner, joiner, std::move(*now), std::move(args));
                break;
            case Command::model:
                if (args.size() == 1 && args.front() == "refresh")
                    return refresh_models(owner, joiner);
                if (args.size() <= 2)
                    return model_control(owner, joiner, std::move(*now), std::move(args));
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
            return HumanFailed{HumanError::reset_prepare, {}, std::move(cleanup)};
        return run_text(owner, joiner, std::move(input.text), std::move(*now), false);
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
    return impl_->configure_identity(std::move(database), std::move(fixture));
}
bool HumanDialogueSession::initialize_identity(bool cold, IdentityReceiptJoiner& joiner) {
    return impl_->initialize_identity(cold, joiner);
}
bool HumanDialogueSession::configure_refresh(std::unique_ptr<HumanModelRefreshSource> source) {
    return impl_->configure_refresh(std::move(source));
}
PluginCommandReceipt HumanDialogueSession::publish_plugin_commands(PluginCommands update,
                                                                   PluginPublishBarrier barrier) {
    return impl_->publish_plugin_commands(std::move(update), std::move(barrier));
}
bool HumanDialogueSession::admits_plugin_command(PluginCommandCall call) const {
    return impl_->admits_plugin_command(std::move(call));
}
PluginActionResolution HumanDialogueSession::resolve_plugin_action(PluginActionQuery query) const {
    return impl_->resolve_plugin_action(std::move(query));
}
bool HumanDialogueSession::activate(std::uint64_t generation) {
    return impl_->activate(generation);
}
bool HumanDialogueSession::close() {
    return impl_->close();
}
ConfigurationReply HumanDialogueSession::configuration(ConfigurationQuery query,
                                                       IdentityReceiptJoiner& joiner) {
    return impl_->configuration(query, joiner);
}
ConfigurationStep HumanDialogueSession::begin_configuration(ConfigurationQuery query) {
    return impl_->begin_configuration(query);
}
ConfigurationStep HumanDialogueSession::resume_configuration(ConfigurationReadWake wake) {
    return impl_->resume_configuration(wake);
}
HumanReply HumanDialogueSession::consume(DialogueOwner& owner, DialogueJoiner& joiner,
                                         HumanLine input) {
    return impl_->consume(owner, joiner, std::move(input), *impl_);
}
HumanReply HumanDialogueSession::consume(DialogueOwner& owner, DialogueJoiner& joiner,
                                         HumanLine input, ConfigurationPort& configuration) {
    return impl_->consume(owner, joiner, std::move(input), configuration);
}
HumanTextRecipe HumanDialogueSession::prepare_text_recipe(DialogueOwner& owner,
                                                          DialogueJoiner& joiner) {
    return impl_->prepare_text_recipe(owner, joiner);
}
AutoProfileResult HumanDialogueSession::auto_profile(AutoProfileInput input) {
    return impl_->auto_profile(std::move(input));
}
HumanReply HumanDialogueSession::active_panel() {
    return impl_->active_panel();
}
HumanControlPlan HumanDialogueSession::classify_control(std::string text) const {
    return impl_->classify_control(std::move(text));
}
std::optional<channel::CommandMenu> HumanDialogueSession::command_menu() {
    return impl_->command_menu();
}
HumanPanelSelection HumanDialogueSession::select_panel(HumanMenuChoice input, std::uint64_t scope) {
    return impl_->select_panel(std::move(input), scope);
}
HumanResidentStep HumanDialogueSession::begin_resident_control(HumanLine line) {
    return impl_->begin_resident_control(std::move(line));
}
HumanResidentStep
HumanDialogueSession::begin_resident_hot_compact(m::budget::PaidHotCompact permit) {
    return impl_->begin_resident_hot_compact(std::move(permit));
}
HumanResidentStep HumanDialogueSession::resume_resident_control(HumanResidentContinuation next,
                                                                CatalogueControlResult result,
                                                                DialogueEpochResult observed) {
    return impl_->resume_resident_control(std::move(next), std::move(result), std::move(observed));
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
