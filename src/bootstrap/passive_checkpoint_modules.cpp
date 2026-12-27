#include "../include/pal_native/drain.hpp"
#include "../include/pal_native/storage/owner.hpp"
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "passive_checkpoint_modules.hpp"
#include "../checklist/owner.hpp"
#include "passive_execution_clock.hpp"
#include "../execution/snapshot_ledger.hpp"
#include <algorithm>
#include <set>
#include "../include/pal_native/thread_affinity.hpp"
#include <functional>

#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native passive checkpoint composition requires exception-disabled compilation
#endif

namespace pal::native_v1::bootstrap {
namespace p = persistence;
namespace tx = persistence::snapshot_transaction;
namespace {
template <class T> PassiveModuleFault failure(std::string module, PassiveStage stage, T evidence) {
    return {transfer::move(module), stage, evidence};
}
PassiveModuleFault transaction_fault(tx::Step step, tx::Code code) {
    return failure(transfer::move(step).module, PassiveStage::transaction, code);
}
struct ModuleBatch {
    tx::Transaction transaction;
    std::optional<PassiveModuleFault> settle(tx::Step step,
                                             std::optional<PassiveModuleFault> fault = {}) {
        auto result = transaction.acknowledge({step.action, step.ticket, step.index, step.module,
                                               fault ? tx::Result::failed : tx::Result::success,
                                               fault ? "module state refused" : ""});
        if (result.code != tx::Code::ok)
            return transaction_fault(transfer::move(step), result.code);
        return fault;
    }
};
PassiveModuleFault checklist_fault(PassiveStage stage, checklist::Failure value) {
    return failure("checklist", stage,
                   PassiveDomainFailure{static_cast<int>(value.code), value.index, value.storage});
}
// A narrow, owning type-erased state interface. Only built-in passive
// factories are selected here. No arbitrary callbacks or tool routing.
struct Port {
    virtual ~Port() = default;
    virtual PassiveOutcome<p::ModuleContribution> capture() = 0;
    virtual std::optional<PassiveModuleFault> finish_restore() = 0;
    virtual bool has_snapshot_records() const noexcept {
        return false;
    }
    virtual std::size_t pending_snapshot_retirements() const noexcept {
        return 0;
    }
    virtual SnapshotCustodyFacts protected_snapshot_history() const {
        return {};
    }
    virtual std::vector<SnapshotHistoryRecord> snapshot_history_records() const {
        return {};
    }
    virtual std::optional<PassiveModuleFault> record_user(std::string) {
        return {};
    }
    virtual std::optional<PassiveModuleFault> retire_results(std::vector<std::string>) {
        return failure("execution", PassiveStage::prepare, tx::Code::invalid);
    }
    virtual PassiveOutcome<std::optional<ChecklistFacts>> checklist_facts() const {
        return std::optional<ChecklistFacts>{};
    }
};
struct PreparedPort {
    virtual ~PreparedPort() = default;
    virtual PassiveOutcome<std::unique_ptr<Port>> install() = 0;
};
using Preparation = PassiveOutcome<std::unique_ptr<PreparedPort>>;
using Prepare = Preparation (*)(std::optional<p::ModuleContribution>, SnapshotRecoveryFacts*);
struct Binding {
    p::manifest::Module declaration;
    Prepare prepare;
    auto sort_key() const noexcept {
        return std::pair{declaration.order, std::string_view(declaration.id)};
    }
};
struct Replacement {
    std::unique_ptr<Port> candidate;
    std::optional<PassiveModuleFault> publish(std::unique_ptr<Port>* slot) {
        if (auto error = candidate->finish_restore())
            return error;
        slot->reset(candidate.release());
        return {};
    }
};
struct Slot {
    std::string id, schema;
    std::unique_ptr<PreparedPort> prepared;
    std::unique_ptr<Port> owner;
    std::optional<PassiveModuleFault> stage(Preparation result) {
        if (std::holds_alternative<PassiveModuleFault>(result))
            return std::get<PassiveModuleFault>(transfer::move(result));
        prepared.reset(std::get<std::unique_ptr<PreparedPort>>(transfer::move(result)).release());
        return {};
    }
    std::optional<PassiveModuleFault> install() {
        auto result = prepared->install();
        prepared.reset();
        if (std::holds_alternative<PassiveModuleFault>(result))
            return std::get<PassiveModuleFault>(transfer::move(result));
        owner.reset(std::get<std::unique_ptr<Port>>(transfer::move(result)).release());
        return {};
    }
};
class ChecklistPort final : public Port {
    checklist::Owner owner_;

  public:
    PassiveOutcome<p::ModuleContribution> capture() override {
        auto captured = owner_.capture();
        if (auto* failed = std::get_if<checklist::Failure>(&captured))
            return checklist_fault(PassiveStage::capture, *failed);
        return std::get<p::ModuleContribution>(transfer::move(captured));
    }
    PassiveOutcome<bool> install(checklist::Prepared value) {
        auto installed = owner_.install(transfer::move(value));
        if (auto* failed = std::get_if<checklist::Failure>(&installed))
            return checklist_fault(PassiveStage::install, *failed);
        return std::get<bool>(installed);
    }
    PassiveOutcome<std::optional<ChecklistFacts>> checklist_facts() const override {
        auto observed = owner_.show();
        if (auto* failed = std::get_if<checklist::Failure>(&observed))
            return checklist_fault(PassiveStage::observe, *failed);
        auto snapshot = std::get<std::optional<checklist::Snapshot>>(transfer::move(observed));
        ChecklistFacts facts;
        facts.active = snapshot.has_value();
        if (snapshot)
            for (auto item = snapshot->plan.begin(); item != snapshot->plan.end(); ++item)
                if (item->status != checklist::Status::completed)
                    facts.remaining.push_back(std::exchange(item->step, {}));
        return std::optional<ChecklistFacts>(transfer::move(facts));
    }
    // Checklist has no deferred references to other owner ports.
    std::optional<PassiveModuleFault> finish_restore() override {
        return {};
    }
};
class PreparedChecklist final : public PreparedPort {
    std::optional<checklist::Prepared> value_;

    std::unique_ptr<ChecklistPort> candidate_ = std::make_unique<ChecklistPort>();

  public:
    explicit PreparedChecklist(std::optional<checklist::Prepared> value)
        : value_(transfer::move(value)) {}
    PassiveOutcome<std::unique_ptr<Port>> install() override {

        if (value_) {
            auto installed = candidate_->install(*std::exchange(value_, std::nullopt));
            if (std::holds_alternative<PassiveModuleFault>(installed))
                return std::get<PassiveModuleFault>(transfer::move(installed));
            if (!std::get<bool>(installed))
                return failure("checklist", PassiveStage::install, tx::Code::invalid);
        }
        return std::unique_ptr<Port>(std::exchange(candidate_, {}));
    }
};
Preparation prepare_checklist(std::optional<p::ModuleContribution> input, SnapshotRecoveryFacts*) {
    if (!input)
        return std::unique_ptr<PreparedPort>(std::make_unique<PreparedChecklist>(std::nullopt));
    auto prepared = checklist::Owner::prepare_restore(*transfer::move(input));
    if (auto* failed = std::get_if<checklist::Failure>(&prepared))
        return checklist_fault(PassiveStage::prepare, *failed);
    return std::unique_ptr<PreparedPort>(std::make_unique<PreparedChecklist>(
        std::get<checklist::Prepared>(transfer::move(prepared))));
}
namespace clock = execution_clock;
namespace logical = execution::logical;
namespace snapshots = execution::snapshots;
PassiveModuleFault clock_failure(PassiveStage stage, int code) {
    return failure("execution", stage, PassiveDomainFailure{code, 0, {}});
}
snapshots::Ref ledger_ref(ir::SnapshotRef value) {
    return {std::exchange(value.snapshot_id, {}),    std::exchange(value.path, {}),
            std::exchange(value.digest, {}),         value.size_bytes,
            std::exchange(value.origin_call_id, {}), std::exchange(value.coverage, {})};
}
ir::SnapshotRef history_ref(snapshots::Ref value) {
    return {std::exchange(value.id, {}),     std::exchange(value.path, {}),
            std::exchange(value.digest, {}), value.size,
            std::exchange(value.origin, {}), std::exchange(value.coverage, {})};
}
PassiveModuleFault snapshot_failure(PassiveStage stage, snapshots::Code code) {
    return clock_failure(stage, 200 + static_cast<int>(code));
}
class ExecutionClockPort final : public Port {
    execution::OwnerCell<logical::Store> owner_;
    struct Custody {
        std::unique_ptr<execution::OwnerCell<snapshots::Ledger>> ledger;
        SnapshotCustodyFacts protected_history;
        std::vector<SnapshotHistoryRecord> history;
        std::set<std::string, std::less<>> pending;
    };
    std::optional<Custody> custody_;

  public:
    bool has_snapshot_records() const noexcept override {
        return custody_.has_value();
    }
    std::size_t pending_snapshot_retirements() const noexcept override {
        return custody_ ? custody_->pending.size() : 0;
    }
    SnapshotCustodyFacts protected_snapshot_history() const override {
        return custody_ ? custody_->protected_history : SnapshotCustodyFacts{};
    }
    std::vector<SnapshotHistoryRecord> snapshot_history_records() const override {
        if (custody_)
            return custody_->history;
        return {};
    }
    PassiveOutcome<p::ModuleContribution> capture() override {
        auto bundle = owner_.read(std::mem_fn(&logical::Store::bundle));
        if (bundle.code != logical::Code::ok)
            return clock_failure(PassiveStage::capture, static_cast<int>(bundle.code));
        std::vector<ir::SnapshotRef> refs;
        if (custody_) {
            auto captured = custody_->ledger->read(std::mem_fn(&snapshots::Ledger::references));
            if (captured.code != snapshots::Code::ok)
                return snapshot_failure(PassiveStage::capture, captured.code);
            refs.reserve(captured.value.size());
            for (auto ref : transfer::Drain{transfer::move(captured).value})
                refs.push_back(history_ref(transfer::move(ref)));
        }
        auto packed = p::encode_value(
            clock::encode(transfer::move(bundle).value, transfer::move(refs),
                          custody_ ? custody_->pending : std::set<std::string, std::less<>>{}));
        if (!packed.failure.ok())
            return failure("execution", PassiveStage::capture, packed.failure);
        return p::ModuleContribution{"execution", "2", {transfer::move(packed).value}};
    }
    std::optional<PassiveModuleFault> install(clock::Restored restored,
                                              SnapshotRecoveryFacts facts) {
        auto code = owner_.apply(std::exchange(restored.logical, {}));
        if (code != logical::Code::ok)
            return clock_failure(PassiveStage::install, static_cast<int>(code));
        if (restored.references.empty() && facts.original.empty() && facts.history.empty())
            return {};
        if (facts.root.empty())
            return clock_failure(PassiveStage::prepare,
                                 static_cast<int>(clock::Code::requires_result_owner));
        auto ledger = std::make_unique<execution::OwnerCell<snapshots::Ledger>>(
            std::exchange(facts.root, {}), "resident-passive");
        // Restore the complete authenticated inventory (including old records
        // which may become unreferenced during interrupted-turn repair).
        // No read, preview, capture, sweep or reap capability is mounted.
        std::vector<snapshots::Ref> incoming;
        incoming.reserve(restored.references.size() + facts.original.size());
        for (auto ref : transfer::Drain{std::exchange(restored.references, {})})
            incoming.push_back(ledger_ref(transfer::move(ref)));
        for (auto ref : transfer::Drain{std::exchange(facts.original, {})})
            incoming.push_back(ledger_ref(transfer::move(ref)));
        snapshots::Transfer binding;
        SnapshotCustodyFacts protected_history{facts.table, {}, {}};

        for (auto row = facts.history.begin(); row != facts.history.end(); ++row) {
            if (!facts.table || !row->token ||
                !protected_history.turns.emplace(row->turn, row->token).second)
                return snapshot_failure(PassiveStage::install, snapshots::Code::invalid);
            snapshots::OwnerUpdate update{
                {snapshots::OwnerKind::history, "pal:resident", row->turn}, {}};
            update.refs.reserve(row->references.size());
            for (auto ref = row->references.begin(); ref != row->references.end(); ++ref) {
                // A debt ID cannot simultaneously be a current history owner.
                if (restored.pending_retirements.contains(ref->snapshot_id))
                    return snapshot_failure(PassiveStage::install, snapshots::Code::conflict);
                protected_history.references.insert_or_assign(ref->snapshot_id, *ref);
                incoming.push_back(ledger_ref(*ref));
                update.refs.push_back(ledger_ref(*ref));
            }
            binding.successors.push_back(transfer::move(update));
        }
        auto loaded = ledger->apply(snapshots::Restore{transfer::move(incoming)});
        if (loaded.code != snapshots::Code::ok)
            return snapshot_failure(PassiveStage::install, loaded.code);
        auto admitted = ledger->apply(snapshots::TransferOwners{transfer::move(binding)});
        if (admitted.code != snapshots::Code::ok)
            return snapshot_failure(PassiveStage::install, admitted.code);
        custody_.emplace(Custody{transfer::move(ledger), transfer::move(protected_history),
                                 transfer::move(facts).history,
                                 transfer::move(restored).pending_retirements});
        return {};
    }
    std::optional<PassiveModuleFault> finish_restore() override {
        if (!custody_)
            return {};
        auto disabled = custody_->ledger->apply(snapshots::Disable{});
        if (disabled.code != snapshots::Code::ok)
            return snapshot_failure(PassiveStage::finish, disabled.code);
        auto result = custody_->ledger->apply(snapshots::FinishRestore{});
        if (result.code != snapshots::Code::ok)
            return snapshot_failure(PassiveStage::finish, result.code);
        return {};
    }
    std::optional<PassiveModuleFault> retire_results(std::vector<std::string> ids) override {
        auto retired = owner_.apply(logical::RetireResults{"pal:resident", transfer::move(ids)});
        if (retired.code != logical::Code::ok)
            return clock_failure(PassiveStage::prepare, static_cast<int>(retired.code));
        return {};
    }
    std::optional<PassiveModuleFault> record_user(std::string turn) override {
        auto result = owner_.apply(logical::BeginTurn{turn, {"pal:resident", turn, 5}}).code;
        if (result != logical::Code::ok)
            return clock_failure(PassiveStage::install, static_cast<int>(result));
        return {};
    }
};
class PreparedClock final : public PreparedPort {
    clock::Restored value_;
    SnapshotRecoveryFacts facts_;

    std::unique_ptr<ExecutionClockPort> port_ = std::make_unique<ExecutionClockPort>();

  public:
    explicit PreparedClock(clock::Restored value, SnapshotRecoveryFacts facts)
        : value_(transfer::move(value)), facts_(transfer::move(facts)) {}
    PassiveOutcome<std::unique_ptr<Port>> install() override {

        if (auto failed = port_->install(std::exchange(value_, {}), std::exchange(facts_, {})))
            return *transfer::move(failed);
        return std::unique_ptr<Port>(std::exchange(port_, {}));
    }
};
Preparation prepare_clock(std::optional<p::ModuleContribution> input, SnapshotRecoveryFacts facts) {
    std::optional<clock::Restored> restored;
    if (input) {
        if (input->schema_version != "2")
            return failure("execution", PassiveStage::prepare,
                           p::manifest::Code::unsupported_schema);
        auto decoded = p::decode_value(std::exchange(input->payload.bytes, {}));
        if (!decoded.failure.ok())
            return failure("execution", PassiveStage::decode, decoded.failure);
        auto value = clock::decode(transfer::move(decoded).value);
        if (auto* error = std::get_if<clock::Code>(&value))
            return clock_failure(PassiveStage::prepare, 100 + static_cast<int>(*error));
        restored.emplace(std::get<clock::Restored>(transfer::move(value)));
    }
    if (!restored)
        restored.emplace();
    if (facts.root.empty() &&
        (!restored->references.empty() || !facts.original.empty() || !facts.history.empty()))
        return clock_failure(PassiveStage::prepare,
                             static_cast<int>(clock::Code::requires_result_owner));
    return std::unique_ptr<PreparedPort>(
        std::make_unique<PreparedClock>(*transfer::move(restored), transfer::move(facts)));
}
}

class PassiveCheckpointPlan::Impl {
  public:
    const ThreadAffinity thread{};
    std::vector<Binding> bindings;
    std::vector<std::string> identities;
    std::string snapshot_root;
};
class PassiveCheckpointModules::Impl {
  public:
    const ThreadAffinity thread{};
    std::vector<Slot> slots;
    std::vector<std::string> identities;
};
PassiveCheckpointPlan::PassiveCheckpointPlan(std::unique_ptr<Impl> impl)
    : impl_(transfer::move(impl)) {}
PassiveCheckpointPlan::~PassiveCheckpointPlan() = default;
PassiveCheckpointModules::PassiveCheckpointModules(std::unique_ptr<Impl> impl)
    : impl_(transfer::move(impl)) {}
PassiveCheckpointModules::~PassiveCheckpointModules() = default;

PassiveOutcome<std::unique_ptr<PassiveCheckpointPlan>>
PassiveCheckpointPlan::bind(std::vector<p::manifest::Module> declared, std::string snapshot_root) {
    auto plan = std::make_unique<Impl>();
    plan->snapshot_root.assign(transfer::move(snapshot_root));
    std::set<std::string> seen;
    for (auto declaration : transfer::Drain{transfer::move(declared)}) {
        if (declaration.id == "memory")
            continue;
        if (!seen.insert(declaration.id).second)
            return failure(std::exchange(declaration.id, {}), PassiveStage::bind,
                           p::manifest::Code::duplicate_module);
        if (declaration.id == "checklist") {
            if (declaration.schema != "1")
                return failure(std::exchange(declaration.id, {}), PassiveStage::bind,
                               p::manifest::Code::unsupported_schema);
            plan->bindings.push_back({transfer::move(declaration), prepare_checklist});
        } else if (declaration.id == "execution") {
            if (declaration.schema != "2")
                return failure(std::exchange(declaration.id, {}), PassiveStage::bind,
                               p::manifest::Code::unsupported_schema);
            plan->bindings.push_back(
                {transfer::move(declaration),
                 [](std::optional<p::ModuleContribution> input, SnapshotRecoveryFacts* facts) {
                     return prepare_clock(transfer::move(input), std::exchange(*facts, {}));
                 }});
        } else
            return failure(std::exchange(declaration.id, {}), PassiveStage::bind,
                           p::manifest::Code::module_set);
    }
    std::ranges::sort(plan->bindings, {}, &Binding::sort_key);
    for (auto binding = plan->bindings.cbegin(); binding != plan->bindings.cend(); ++binding)
        plan->identities.push_back(binding->declaration.id);
    {
        auto published = storage::try_owner<PassiveCheckpointPlan>(transfer::move(plan));
        if (!published)
            return failure("", PassiveStage::bind, tx::Code::exhausted);
        return published;
    }
}

PassiveOutcome<std::unique_ptr<PassiveCheckpointModules>>
PassiveCheckpointPlan::restore(p::Bytes shell, bool existed, std::vector<ir::SnapshotRef> original,
                               std::vector<SnapshotHistoryRecord> history, std::uint64_t table) {
    if (!impl_->thread.here())
        return failure("", PassiveStage::transaction, tx::Code::wrong_owner);
    if ((!original.empty() || !history.empty()) &&
        std::ranges::find(impl_->identities, "execution") == impl_->identities.end())
        return clock_failure(PassiveStage::prepare,
                             static_cast<int>(clock::Code::requires_result_owner));
    SnapshotRecoveryFacts facts{impl_->snapshot_root, table, transfer::move(original),
                                transfer::move(history)};
    auto candidate = std::make_unique<PassiveCheckpointModules::Impl>();
    candidate->identities.assign(impl_->identities.begin(), impl_->identities.end());
    for (auto binding = impl_->bindings.cbegin(); binding != impl_->bindings.cend(); ++binding)
        candidate->slots.push_back({binding->declaration.id, binding->declaration.schema, {}, {}});
    p::Json records;
    if (existed && !candidate->slots.empty()) {
        auto decoded = p::decode_value(transfer::move(shell));
        if (!decoded.failure.ok())
            return failure("", PassiveStage::decode, decoded.failure);
        if (!decoded.value.is_object() || !decoded.value.contains("modules") ||
            !decoded.value["modules"].is_object())
            return failure("", PassiveStage::decode, p::manifest::Code::invalid_payload);
        wire_json::replace(&records, std::exchange(decoded.value["modules"], {}));
    }
    // This transaction sequences only the auxiliary graph. Memory's real
    // preparation and journal receipt remain with its actual owner. No
    // synthetic Memory receipt is issued here.
    ModuleBatch batch{tx::Transaction({tx::Mode::restore, candidate->identities})};
    for (;;) {
        auto step = batch.transaction.next();
        if (step.code != tx::Code::ok)
            return transaction_fault(step, step.code);
        if (step.action == tx::Action::done) {
            auto published =
                storage::try_owner<PassiveCheckpointModules>(transfer::move(candidate));
            if (!published)
                return failure("", PassiveStage::install, tx::Code::exhausted);
            return published;
        }
        if (step.index >= candidate->slots.size() || step.module != candidate->slots[step.index].id)
            return transaction_fault(step, tx::Code::invalid);
        auto* slot = &candidate->slots[step.index];
        std::optional<PassiveModuleFault> refused;
        switch (step.action) {
        case tx::Action::prepare: {
            std::optional<p::ModuleContribution> input;
            if (existed) {
                auto found = records.find(slot->id);
                if (found == records.end() || !found->is_object() ||
                    !found->contains("schema_version") || !(*found)["schema_version"].is_string() ||
                    !found->contains("payload")) {
                    refused.emplace(failure(slot->id, PassiveStage::prepare,
                                            p::manifest::Code::invalid_payload));
                    break;
                }
                auto packed = p::encode_snapshot(&(*found)["payload"]);
                if (!packed.failure.ok()) {
                    refused.emplace(failure(slot->id, PassiveStage::prepare, packed.failure));
                    break;
                }
                input.emplace(p::ModuleContribution{slot->id,
                                                    (*found)["schema_version"].get<std::string>(),
                                                    {transfer::move(packed).value}});
            }
            if (auto error =
                    slot->stage(impl_->bindings[step.index].prepare(transfer::move(input), &facts)))
                refused.emplace(*transfer::move(error));
            if (!refused && !slot->prepared)
                refused.emplace(transaction_fault(step, tx::Code::invalid));
            break;
        }
        case tx::Action::install: {
            if (!slot->prepared || slot->owner)
                return transaction_fault(step, tx::Code::invalid);
            if (auto error = slot->install())
                refused.emplace(*transfer::move(error));
            if (!refused && !slot->owner)
                refused.emplace(transaction_fault(step, tx::Code::invalid));
            break;
        }
        case tx::Action::finish:
            if (!slot->owner)
                return transaction_fault(step, tx::Code::invalid);
            if (auto error = slot->owner->finish_restore())
                refused.emplace(*transfer::move(error));
            break;
        default:
            return transaction_fault(step, tx::Code::invalid);
        }
        if (auto fault = batch.settle(transfer::move(step), transfer::move(refused)))
            return *transfer::move(fault);
    }
}

std::optional<PassiveModuleFault>
PassiveCheckpointPlan::bind_turn_captures(PassiveCheckpointModules* current, std::uint64_t table,
                                          SnapshotHistoryRecord incoming) {
    if (!impl_->thread.here() || current->impl_->thread != impl_->thread ||
        current->impl_->identities != impl_->identities)
        return failure("execution", PassiveStage::prepare, tx::Code::wrong_owner);
    auto slot = std::ranges::find(current->impl_->slots, "execution", &Slot::id);
    if (slot == current->impl_->slots.end() || !slot->owner || !table || !incoming.token ||
        incoming.turn.empty() || incoming.references.empty())
        return failure("execution", PassiveStage::prepare, tx::Code::invalid);
    auto previous = slot->owner->protected_snapshot_history();
    if (previous.table && previous.table != table)
        return snapshot_failure(PassiveStage::prepare, snapshots::Code::stale);
    auto rows = slot->owner->snapshot_history_records();
    auto prior = std::ranges::find(rows, incoming.turn, &SnapshotHistoryRecord::turn);
    if (prior != rows.end()) {
        if (prior->references.size() > incoming.references.size())
            return snapshot_failure(PassiveStage::prepare, snapshots::Code::conflict);
        for (std::size_t i = 0; i < prior->references.size(); ++i)
            if (!same_snapshot_content(&prior->references[i], &incoming.references[i]))
                return snapshot_failure(PassiveStage::prepare, snapshots::Code::conflict);
    }
    if (prior != rows.end() && prior->token >= incoming.token) {
        if (prior->token != incoming.token ||
            prior->references.size() != incoming.references.size())
            return snapshot_failure(PassiveStage::prepare, snapshots::Code::stale);
        return {};
    }
    // Already published IDs cannot be reassigned by a plugin. A later
    // round in this same turn can only append new immutable captures.
    std::set<std::string_view> seen;
    for (std::size_t i = 0; i < incoming.references.size(); ++i) {
        auto const* id = &incoming.references[i].snapshot_id;
        if (!seen.insert(*id).second || ((prior == rows.end() || i >= prior->references.size()) &&
                                         previous.references.contains(*id)))
            return snapshot_failure(PassiveStage::prepare, snapshots::Code::conflict);
    }
    if (prior != rows.end()) {
        // Retain the turn identity, including the updated coverage of earlier snapshots.
        prior->references.clear();
        prior->references.reserve(incoming.references.size());
        for (auto item : transfer::Drain{std::exchange(incoming.references, {})})
            prior->references.push_back(transfer::move(item));
        prior->token = incoming.token;
    } else
        rows.push_back(transfer::move(incoming));
    auto current_clock = slot->owner->capture();
    if (std::holds_alternative<PassiveModuleFault>(current_clock))
        return std::get<PassiveModuleFault>(transfer::move(current_clock));
    SnapshotRecoveryFacts facts{impl_->snapshot_root, table, {}, transfer::move(rows)};
    auto prepared = prepare_clock(std::get<p::ModuleContribution>(transfer::move(current_clock)),
                                  transfer::move(facts));
    if (std::holds_alternative<PassiveModuleFault>(prepared))
        return std::get<PassiveModuleFault>(transfer::move(prepared));
    auto installed = std::get<std::unique_ptr<PreparedPort>>(prepared)->install();
    if (std::holds_alternative<PassiveModuleFault>(installed))
        return std::get<PassiveModuleFault>(transfer::move(installed));
    return Replacement{std::get<std::unique_ptr<Port>>(transfer::move(installed))}.publish(
        &slot->owner);
}

// Hold the detached graph through retirement and capture. A proof is
// calculated over the contribution belonging to that exact graph.
struct PassiveCheckpointPlan::Detached {
    std::unique_ptr<PassiveCheckpointModules> modules;
    struct Sealed {
        std::unique_ptr<PassiveCheckpointModules> modules;
        PassiveContributions values;
        std::size_t execution;
        std::optional<SnapshotContributionDigest> digest() const {
            SnapshotContributionDigest out{};
            auto const* data = &values[execution].payload.bytes;
            if (!SHA256(data->data(), data->size(), out.data()))
                return {};
            return out;
        }
    };
    PassiveOutcome<PassiveContributions> defaults() {
        return modules->capture();
    }
    PassiveOutcome<Sealed> seal(std::optional<std::size_t> pending,
                                std::optional<std::vector<std::string>> retire = {}) {
        auto slot = std::ranges::find(modules->impl_->slots, "execution", &Slot::id);
        if (slot == modules->impl_->slots.end() || !slot->owner ||
            (pending && modules->pending_snapshot_retirements() != *pending))
            return failure("execution", PassiveStage::prepare, tx::Code::invalid);
        if (retire) {
            if (auto refused = slot->owner->retire_results(*transfer::move(retire)))
                return *transfer::move(refused);
        }
        auto captured = modules->capture();
        if (std::holds_alternative<PassiveModuleFault>(captured))
            return std::get<PassiveModuleFault>(transfer::move(captured));
        auto values = std::get<PassiveContributions>(transfer::move(captured));
        auto execution = std::ranges::find(values, "execution", &p::ModuleContribution::module_id);
        if (execution == values.end() || execution->schema_version != "2")
            return failure("execution", PassiveStage::prepare, tx::Code::invalid);
        auto index = static_cast<std::size_t>(execution - values.begin());
        return Sealed{std::exchange(modules, {}), transfer::move(values), index};
    }
};

PassiveOutcome<PassiveRetirementCandidate>
PassiveCheckpointPlan::prepare_result_retirement(PassiveCheckpointModules* current,
                                                 history::LogicalResultCut cut) {
    if (!impl_->thread.here() || current->impl_->thread != impl_->thread ||
        current->impl_->identities != impl_->identities)
        return failure("execution", PassiveStage::prepare, tx::Code::wrong_owner);
    if (std::ranges::find(impl_->identities, "execution") == impl_->identities.end())
        return clock_failure(PassiveStage::prepare,
                             static_cast<int>(clock::Code::requires_result_owner));
    if (current->has_snapshot_records())
        return clock_failure(PassiveStage::prepare,
                             static_cast<int>(clock::Code::requires_result_owner));
    std::optional<p::Bytes> shell;
    std::optional<PassiveContributions> source;
    if (cut.whole) {
        // Compact is a cold transaction. Clone the passive contribution through
        // its real generated restore path, preserving unrelated checklist and
        // logical lifetime data. No new physical or tool route is constructed.
        auto captured = current->capture();
        if (std::holds_alternative<PassiveModuleFault>(captured))
            return std::get<PassiveModuleFault>(transfer::move(captured));
        source.emplace(std::get<PassiveContributions>(transfer::move(captured)));
        p::Json records = p::Json::object();
        for (auto row = source->cbegin(); row != source->cend(); ++row) {
            auto decoded = p::decode_value(row->payload.bytes);
            if (!decoded.failure.ok())
                return failure(row->module_id, PassiveStage::decode, decoded.failure);
            records.emplace(row->module_id, p::Json{{"schema_version", row->schema_version},
                                                    {"payload", transfer::move(decoded).value}});
        }
        auto encoded = p::encode_value(p::Json{{"modules", transfer::move(records)}});
        if (!encoded.failure.ok())
            return failure("execution", PassiveStage::prepare, encoded.failure);
        shell.emplace(transfer::move(encoded).value);
    }
    auto restored = restore(transfer::move(shell).value_or(p::Bytes{}), cut.whole.has_value());
    if (std::holds_alternative<PassiveModuleFault>(restored))
        return std::get<PassiveModuleFault>(transfer::move(restored));
    auto sealed =
        Detached{std::get<std::unique_ptr<PassiveCheckpointModules>>(transfer::move(restored))}
            .seal({}, cut.whole ? std::optional{cut.removed} : std::nullopt);
    if (std::holds_alternative<PassiveModuleFault>(sealed))
        return std::get<PassiveModuleFault>(transfer::move(sealed));
    auto graph = std::get<Detached::Sealed>(transfer::move(sealed));
    auto digest = graph.digest();
    if (!digest)
        return failure("execution", PassiveStage::prepare, tx::Code::invalid);
    auto modules = std::exchange(graph.modules, {});
    return PassiveRetirementCandidate{transfer::move(modules), transfer::move(graph).values,
                                      LogicalRetirementProof(transfer::move(cut), *digest),
                                      transfer::move(source).value_or(PassiveContributions{})};
}

PassiveOutcome<PassiveRetirementCandidate>
PassiveCheckpointPlan::prepare_snapshot_compact(PassiveCheckpointModules* current,
                                                history::LogicalResultCut logical_cut,
                                                SnapshotCompactCut cut) {
    if (!impl_->thread.here() || current->impl_->thread != impl_->thread ||
        current->impl_->identities != impl_->identities)
        return failure("execution", PassiveStage::prepare, tx::Code::wrong_owner);
    if (!logical_cut.whole || *logical_cut.whole != cut.whole || !cut.whole || !logical_cut.table ||
        cut.before.table != logical_cut.table || cut.after.table != logical_cut.table ||
        !current->has_snapshot_records())
        return failure("execution", PassiveStage::prepare, tx::Code::invalid);
    auto found = std::ranges::find(current->impl_->slots, "execution", &Slot::id);
    if (found == current->impl_->slots.end() || !found->owner)
        return failure("execution", PassiveStage::prepare, tx::Code::invalid);
    auto protected_history = found->owner->protected_snapshot_history();
    if (protected_history.references.empty() && protected_history.turns.empty())
        protected_history.table = cut.before.table;
    if (!same_snapshot_custody(&protected_history, &cut.before))
        return snapshot_failure(PassiveStage::prepare, snapshots::Code::stale);
    auto retained = found->owner->snapshot_history_records();
    auto original = std::exchange(retained, {});
    for (auto row : transfer::Drain{transfer::move(original)})
        if (cut.after.turns.contains(row.turn))
            retained.push_back(transfer::move(row));
    SnapshotCustodyFacts retained_facts{cut.after.table, {}, {}};
    for (auto row = retained.cbegin(); row != retained.cend(); ++row) {
        if (!retained_facts.turns.emplace(row->turn, row->token).second)
            return snapshot_failure(PassiveStage::prepare, snapshots::Code::conflict);
        for (auto ref = row->references.cbegin(); ref != row->references.cend(); ++ref) {
            auto [prior, inserted] = retained_facts.references.emplace(ref->snapshot_id, *ref);
            if (!inserted && !same_snapshot_content(&prior->second, &*ref))
                return snapshot_failure(PassiveStage::prepare, snapshots::Code::conflict);
        }
    }
    if (!same_snapshot_custody(&retained_facts, &cut.after))
        return snapshot_failure(PassiveStage::prepare, snapshots::Code::stale);
    auto captured = current->capture();
    if (std::holds_alternative<PassiveModuleFault>(captured))
        return std::get<PassiveModuleFault>(transfer::move(captured));
    auto source = std::get<PassiveContributions>(transfer::move(captured));
    p::Json records = p::Json::object();
    std::size_t pending_count{};
    for (auto part = source.cbegin(); part != source.cend(); ++part) {
        auto decoded = p::decode_value(part->payload.bytes);
        if (!decoded.failure.ok())
            return failure(part->module_id, PassiveStage::decode, decoded.failure);
        if (part->module_id == "execution") {
            auto value = clock::decode(std::exchange(decoded.value, {}));
            auto* actual = std::get_if<clock::Restored>(&value);
            if (!actual)
                return failure("execution", PassiveStage::prepare, tx::Code::invalid);
            for (auto edge = cut.before.references.cbegin(); edge != cut.before.references.cend();
                 ++edge) {
                auto existing = std::ranges::find(actual->references, edge->first,
                                                  &ir::SnapshotRef::snapshot_id);
                if (existing == actual->references.end() ||
                    !same_snapshot_content(&*existing, &edge->second) ||
                    actual->pending_retirements.contains(edge->first))
                    return snapshot_failure(PassiveStage::prepare, snapshots::Code::conflict);
                if (!cut.after.references.contains(edge->first))
                    actual->pending_retirements.insert(edge->first);
            }
            pending_count = actual->pending_retirements.size();
            wire_json::replace(&decoded.value,
                               clock::encode(std::exchange(actual->logical, {}),
                                             std::exchange(actual->references, {}),
                                             std::exchange(actual->pending_retirements, {})));
        }
        records.emplace(part->module_id, p::Json{{"schema_version", part->schema_version},
                                                 {"payload", transfer::move(decoded).value}});
    }
    auto encoded = p::encode_value(p::Json{{"modules", transfer::move(records)}});
    if (!encoded.failure.ok())
        return failure("execution", PassiveStage::prepare, encoded.failure);
    auto restored =
        restore(transfer::move(encoded).value, true, {}, transfer::move(retained), cut.after.table);
    if (std::holds_alternative<PassiveModuleFault>(restored))
        return std::get<PassiveModuleFault>(transfer::move(restored));
    auto sealed =
        Detached{std::get<std::unique_ptr<PassiveCheckpointModules>>(transfer::move(restored))}
            .seal(pending_count, logical_cut.removed);
    if (std::holds_alternative<PassiveModuleFault>(sealed))
        return std::get<PassiveModuleFault>(transfer::move(sealed));
    auto graph = std::get<Detached::Sealed>(transfer::move(sealed));
    auto digest = graph.digest();
    if (!digest)
        return failure("execution", PassiveStage::prepare, tx::Code::invalid);
    auto modules = std::exchange(graph.modules, {});
    return PassiveRetirementCandidate{transfer::move(modules), transfer::move(graph).values,
                                      LogicalRetirementProof(transfer::move(logical_cut), *digest),
                                      transfer::move(source),
                                      SnapshotCompactProof(transfer::move(cut), *digest)};
}

PassiveOutcome<PassiveSnapshotResetCandidate>
PassiveCheckpointPlan::prepare_snapshot_reset(PassiveCheckpointModules* current,
                                              history::LogicalResultCut cut) {
    if (!impl_->thread.here() || current->impl_->thread != impl_->thread ||
        current->impl_->identities != impl_->identities)
        return failure("execution", PassiveStage::prepare, tx::Code::wrong_owner);
    if (cut.whole || !cut.table || !current->has_snapshot_records())
        return failure("execution", PassiveStage::prepare, tx::Code::invalid);
    auto found = std::ranges::find(current->impl_->slots, "execution", &Slot::id);
    if (found == current->impl_->slots.end() || !found->owner)
        return failure("execution", PassiveStage::prepare, tx::Code::invalid);
    auto source = found->owner->protected_snapshot_history();
    if (!source.references.empty() && source.table != cut.table)
        return snapshot_failure(PassiveStage::prepare, snapshots::Code::stale);
    source.table = cut.table;
    auto captured = found->owner->capture();
    if (std::holds_alternative<PassiveModuleFault>(captured))
        return std::get<PassiveModuleFault>(transfer::move(captured));
    auto old = std::get<p::ModuleContribution>(transfer::move(captured));
    auto decoded = p::decode_value(transfer::move(old).payload.bytes);
    if (!decoded.failure.ok())
        return failure("execution", PassiveStage::decode, decoded.failure);
    auto value = clock::decode(transfer::move(decoded).value);
    auto* actual = std::get_if<clock::Restored>(&value);
    if (!actual || actual->references.empty())
        return failure("execution", PassiveStage::prepare, tx::Code::invalid);
    auto pending = std::exchange(actual->pending_retirements, {});
    for (auto edge = source.references.cbegin(); edge != source.references.cend(); ++edge) {
        auto existing =
            std::ranges::find(actual->references, edge->first, &ir::SnapshotRef::snapshot_id);
        if (existing == actual->references.end() ||
            !same_snapshot_content(&*existing, &edge->second))
            return snapshot_failure(PassiveStage::prepare, snapshots::Code::conflict);
        pending.insert(edge->first);
    }
    auto pending_count = pending.size();
    // Preserve every physical record. Only the history-owned subset is
    // transferred to explicit durable retirement debt. Unbound records
    // never become cleanup authority merely because the user reset L1.
    auto empty = restore({}, false);
    if (std::holds_alternative<PassiveModuleFault>(empty))
        return std::get<PassiveModuleFault>(transfer::move(empty));
    auto contributions =
        Detached{std::get<std::unique_ptr<PassiveCheckpointModules>>(transfer::move(empty))}
            .defaults();
    if (std::holds_alternative<PassiveModuleFault>(contributions))
        return std::get<PassiveModuleFault>(transfer::move(contributions));
    p::Json records = p::Json::object();
    for (auto row :
         transfer::Drain{std::get<PassiveContributions>(transfer::move(contributions))}) {
        if (row.module_id == "execution") {
            records.emplace(
                row.module_id,
                p::Json{{"schema_version", row.schema_version},
                        {"payload", clock::encode({}, std::exchange(actual->references, {}),
                                                  std::exchange(pending, {}))}});
        } else {
            auto payload = p::decode_value(std::exchange(row.payload.bytes, {}));
            if (!payload.failure.ok())
                return failure(row.module_id, PassiveStage::decode, payload.failure);
            records.emplace(row.module_id, p::Json{{"schema_version", row.schema_version},
                                                   {"payload", transfer::move(payload).value}});
        }
    }
    auto shell = p::encode_value(p::Json{{"modules", transfer::move(records)}});
    if (!shell.failure.ok())
        return failure("execution", PassiveStage::prepare, shell.failure);
    auto restored = restore(transfer::move(shell).value, true);
    if (std::holds_alternative<PassiveModuleFault>(restored))
        return std::get<PassiveModuleFault>(transfer::move(restored));
    auto sealed =
        Detached{std::get<std::unique_ptr<PassiveCheckpointModules>>(transfer::move(restored))}
            .seal(pending_count);
    if (std::holds_alternative<PassiveModuleFault>(sealed))
        return std::get<PassiveModuleFault>(transfer::move(sealed));
    auto graph = std::get<Detached::Sealed>(transfer::move(sealed));
    auto digest = graph.digest();
    if (!digest)
        return failure("execution", PassiveStage::prepare, tx::Code::invalid);
    auto modules = std::exchange(graph.modules, {});
    return PassiveSnapshotResetCandidate{
        transfer::move(modules), transfer::move(graph).values,
        LogicalRetirementProof(transfer::move(cut), *digest),
        SnapshotResetProof(transfer::move(source), *digest, pending_count)};
}

// Prepare the exact acknowledgement graph without publishing anything.
// The physical effect and journal commit must join before replacing the
// live graph. Current History bindings and unrelated module state survive.
PassiveOutcome<PassiveSnapshotCleanupCandidate>
PassiveCheckpointPlan::prepare_snapshot_cleanup(PassiveCheckpointModules* current) {
    if (!impl_->thread.here() || current->impl_->thread != impl_->thread ||
        current->impl_->identities != impl_->identities)
        return failure("execution", PassiveStage::prepare, tx::Code::wrong_owner);
    auto found = std::ranges::find(current->impl_->slots, "execution", &Slot::id);
    if (found == current->impl_->slots.end() || !found->owner ||
        !found->owner->pending_snapshot_retirements())
        return failure("execution", PassiveStage::prepare, tx::Code::invalid);
    auto history = found->owner->protected_snapshot_history();
    auto history_rows = found->owner->snapshot_history_records();
    auto captured = current->capture();
    if (std::holds_alternative<PassiveModuleFault>(captured))
        return std::get<PassiveModuleFault>(transfer::move(captured));
    std::optional<p::Bytes> source;
    std::vector<ir::SnapshotRef> retired;
    p::Json records = p::Json::object();
    for (auto part : transfer::Drain{std::get<PassiveContributions>(transfer::move(captured))}) {
        auto payload = p::decode_value(part.payload.bytes);
        if (!payload.failure.ok())
            return failure(part.module_id, PassiveStage::decode, payload.failure);
        if (part.module_id == "execution") {
            source.emplace(std::exchange(part.payload.bytes, {}));
            auto decoded = clock::decode(std::exchange(payload.value, {}));
            if (!std::holds_alternative<clock::Restored>(decoded))
                return failure("execution", PassiveStage::prepare, tx::Code::invalid);
            auto actual = std::get<clock::Restored>(transfer::move(decoded));
            if (actual.pending_retirements.size() != found->owner->pending_snapshot_retirements())
                return failure("execution", PassiveStage::prepare, tx::Code::invalid);
            std::vector<ir::SnapshotRef> retained;
            for (auto ref : transfer::Drain{std::exchange(actual.references, {})}) {
                if (!actual.pending_retirements.contains(ref.snapshot_id))
                    retained.push_back(transfer::move(ref));
                else {
                    if (history.references.contains(ref.snapshot_id))
                        return snapshot_failure(PassiveStage::prepare, snapshots::Code::conflict);
                    retired.push_back(transfer::move(ref));
                }
            }
            if (retired.size() != actual.pending_retirements.size())
                return failure("execution", PassiveStage::prepare, tx::Code::invalid);
            wire_json::replace(&payload.value, clock::encode(std::exchange(actual.logical, {}),
                                                             transfer::move(retained)));
        }
        records.emplace(part.module_id, p::Json{{"schema_version", part.schema_version},
                                                {"payload", transfer::move(payload).value}});
    }
    if (!source || source->empty() || retired.empty())
        return failure("execution", PassiveStage::prepare, tx::Code::invalid);
    auto shell = p::encode_value(p::Json{{"modules", transfer::move(records)}});
    if (!shell.failure.ok())
        return failure("execution", PassiveStage::prepare, shell.failure);
    auto restored =
        restore(transfer::move(shell).value, true, {}, transfer::move(history_rows), history.table);
    if (std::holds_alternative<PassiveModuleFault>(restored))
        return std::get<PassiveModuleFault>(transfer::move(restored));
    auto sealed =
        Detached{std::get<std::unique_ptr<PassiveCheckpointModules>>(transfer::move(restored))}
            .seal(0);
    if (std::holds_alternative<PassiveModuleFault>(sealed))
        return std::get<PassiveModuleFault>(transfer::move(sealed));
    auto graph = std::get<Detached::Sealed>(transfer::move(sealed));
    auto bytes = std::exchange(graph.values[graph.execution].payload.bytes, {});
    return PassiveSnapshotCleanupCandidate{transfer::move(graph).modules,
                                           p::snapshot_retirement::Plan(*transfer::move(source),
                                                                        transfer::move(bytes),
                                                                        transfer::move(retired))};
}

PassiveOutcome<std::optional<ChecklistFacts>> PassiveCheckpointModules::checklist_facts() const {
    if (!impl_->thread.here())
        return failure("checklist", PassiveStage::observe, tx::Code::wrong_owner);
    for (auto slot = impl_->slots.cbegin(); slot != impl_->slots.cend(); ++slot) {
        if (slot->id != "checklist")
            continue;
        if (!slot->owner)
            return failure(slot->id, PassiveStage::observe, tx::Code::invalid);
        auto facts = slot->owner->checklist_facts();
        if (auto* value = std::get_if<std::optional<ChecklistFacts>>(&facts); value && !*value)
            return failure(slot->id, PassiveStage::observe, tx::Code::invalid);
        return facts;
    }
    return std::optional<ChecklistFacts>{};
}

std::optional<PassiveModuleFault> PassiveCheckpointModules::record_user(std::string turn) {
    if (!impl_->thread.here())
        return failure("", PassiveStage::transaction, tx::Code::wrong_owner);
    for (auto slot = impl_->slots.begin(); slot != impl_->slots.end(); ++slot) {
        if (slot->id != "execution")
            continue;
        if (!slot->owner)
            return failure(slot->id, PassiveStage::transaction, tx::Code::invalid);
        return slot->owner->record_user(transfer::move(turn));
    }
    return {};
}

bool PassiveCheckpointModules::has_snapshot_records() const noexcept {
    if (!impl_->thread.here())
        return true;
    for (auto slot = impl_->slots.cbegin(); slot != impl_->slots.cend(); ++slot)
        if (slot->id == "execution" && (!slot->owner || slot->owner->has_snapshot_records()))
            return true;
    return false;
}
std::size_t PassiveCheckpointModules::pending_snapshot_retirements() const noexcept {
    if (!impl_->thread.here())
        return 0;
    for (auto slot = impl_->slots.cbegin(); slot != impl_->slots.cend(); ++slot)
        if (slot->id == "execution" && slot->owner)
            return slot->owner->pending_snapshot_retirements();
    return 0;
}
PassiveOutcome<PassiveContributions> PassiveCheckpointModules::capture() {
    auto result = capture_checkpoint();
    if (std::holds_alternative<PassiveModuleFault>(result))
        return std::get<PassiveModuleFault>(transfer::move(result));
    return std::get<PassiveCheckpointCapture>(transfer::move(result)).values;
}
PassiveOutcome<PassiveCheckpointCapture> PassiveCheckpointModules::capture_checkpoint() {
    if (!impl_->thread.here())
        return failure("", PassiveStage::transaction, tx::Code::wrong_owner);
    PassiveCheckpointCapture result;
    result.values.reserve(impl_->slots.size());
    ModuleBatch batch{tx::Transaction({tx::Mode::capture, impl_->identities})};
    for (;;) {
        auto step = batch.transaction.next();
        if (step.code != tx::Code::ok)
            return transaction_fault(step, step.code);
        if (step.action == tx::Action::done)
            return result;
        if (step.action != tx::Action::capture || step.index >= impl_->slots.size() ||
            step.module != impl_->slots[step.index].id)
            return transaction_fault(step, tx::Code::invalid);
        auto* slot = &impl_->slots[step.index];
        if (!slot->owner)
            return transaction_fault(step, tx::Code::invalid);
        auto captured = slot->owner->capture();
        std::optional<PassiveModuleFault> refused;
        if (std::holds_alternative<PassiveModuleFault>(captured))
            refused.emplace(std::get<PassiveModuleFault>(transfer::move(captured)));
        else {
            auto part = std::get<p::ModuleContribution>(transfer::move(captured));
            if (part.module_id != slot->id)
                refused.emplace(
                    failure(slot->id, PassiveStage::capture, p::manifest::Code::module_set));
            else if (part.schema_version != slot->schema)
                refused.emplace(failure(slot->id, PassiveStage::capture,
                                        p::manifest::Code::unsupported_schema));
            else {
                auto history = slot->owner->protected_snapshot_history();
                if (!history.references.empty()) {
                    std::array<unsigned char, SHA256_DIGEST_LENGTH> digest{};
                    if (slot->id != "execution" || result.snapshots ||
                        !SHA256(part.payload.bytes.data(), part.payload.bytes.size(),
                                digest.data()))
                        refused.emplace(
                            failure(slot->id, PassiveStage::capture, tx::Code::invalid));
                    else
                        result.snapshots.emplace(
                            SnapshotCustodyProof(transfer::move(history), digest));
                }
                if (!refused)
                    result.values.push_back(transfer::move(part));
            }
        }
        if (auto fault = batch.settle(transfer::move(step), transfer::move(refused)))
            return *transfer::move(fault);
    }
}
}
