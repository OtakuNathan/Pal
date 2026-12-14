#include "passive_checkpoint_modules.hpp"
#include "../checklist/owner.hpp"
#include "passive_execution_clock.hpp"
#include "../execution/snapshot_ledger.hpp"
#include <algorithm>
#include <set>
#include <thread>

#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native passive checkpoint composition requires exception-disabled compilation
#endif

namespace pal::native_v1::bootstrap {
namespace p = persistence;
namespace tx = persistence::snapshot_transaction;
namespace {
template <class T> PassiveModuleFault failure(std::string module, PassiveStage stage, T evidence) {
    return {std::move(module), stage, evidence};
}
PassiveModuleFault transaction_fault(tx::Step step, tx::Code code) {
    return failure(std::move(step.module), PassiveStage::transaction, code);
}
std::optional<PassiveModuleFault> settle(tx::Transaction& transaction, tx::Step step,
                                         std::optional<PassiveModuleFault> fault = {}) {
    auto result = transaction.acknowledge({step.action, step.ticket, step.index, step.module,
                                           fault ? tx::Result::failed : tx::Result::success,
                                           fault ? "module state refused" : ""});
    if (result.code != tx::Code::ok)
        return transaction_fault(std::move(step), result.code);
    return fault;
}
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
using Prepare = Preparation (*)(std::optional<p::ModuleContribution>, SnapshotRecoveryFacts const&);
struct Binding {
    p::manifest::Module declaration;
    Prepare prepare;
};
struct Slot {
    std::string id, schema;
    std::unique_ptr<PreparedPort> prepared;
    std::unique_ptr<Port> owner;
};
class ChecklistPort final : public Port {
    checklist::Owner owner_;

  public:
    PassiveOutcome<p::ModuleContribution> capture() override {
        auto captured = owner_.capture();
        if (auto* failed = std::get_if<checklist::Failure>(&captured))
            return checklist_fault(PassiveStage::capture, *failed);
        return std::get<p::ModuleContribution>(std::move(captured));
    }
    PassiveOutcome<bool> install(checklist::Prepared value) {
        auto installed = owner_.install(std::move(value));
        if (auto* failed = std::get_if<checklist::Failure>(&installed))
            return checklist_fault(PassiveStage::install, *failed);
        return std::get<bool>(installed);
    }
    PassiveOutcome<std::optional<ChecklistFacts>> checklist_facts() const override {
        auto observed = owner_.show();
        if (auto* failed = std::get_if<checklist::Failure>(&observed))
            return checklist_fault(PassiveStage::observe, *failed);
        auto snapshot = std::get<std::optional<checklist::Snapshot>>(std::move(observed));
        ChecklistFacts facts;
        facts.active = snapshot.has_value();
        if (snapshot)
            for (auto& item : snapshot->plan)
                if (item.status != checklist::Status::completed)
                    facts.remaining.push_back(std::move(item.step));
        return std::optional<ChecklistFacts>(std::move(facts));
    }
    // Checklist has no deferred references to other owner ports.
    std::optional<PassiveModuleFault> finish_restore() override {
        return {};
    }
};
class PreparedChecklist final : public PreparedPort {
    std::optional<checklist::Prepared> value_;

  public:
    explicit PreparedChecklist(std::optional<checklist::Prepared> value)
        : value_(std::move(value)) {}
    PassiveOutcome<std::unique_ptr<Port>> install() override {
        auto candidate = std::make_unique<ChecklistPort>();
        if (value_) {
            auto installed = candidate->install(std::move(*value_));
            if (auto* failed = std::get_if<PassiveModuleFault>(&installed))
                return std::move(*failed);
            if (!std::get<bool>(installed))
                return failure("checklist", PassiveStage::install, tx::Code::invalid);
        }
        return std::unique_ptr<Port>(std::move(candidate));
    }
};
Preparation prepare_checklist(std::optional<p::ModuleContribution> input,
                              SnapshotRecoveryFacts const&) {
    if (!input)
        return std::unique_ptr<PreparedPort>(std::make_unique<PreparedChecklist>(std::nullopt));
    auto prepared = checklist::Owner::prepare_restore(std::move(*input));
    if (auto* failed = std::get_if<checklist::Failure>(&prepared))
        return checklist_fault(PassiveStage::prepare, *failed);
    return std::unique_ptr<PreparedPort>(
        std::make_unique<PreparedChecklist>(std::get<checklist::Prepared>(std::move(prepared))));
}
namespace clock = execution_clock;
namespace logical = execution::logical;
namespace snapshots = execution::snapshots;
PassiveModuleFault clock_failure(PassiveStage stage, int code) {
    return failure("execution", stage, PassiveDomainFailure{code, 0, {}});
}
snapshots::Ref ledger_ref(ir::SnapshotRef value) {
    return {std::move(value.snapshot_id),    std::move(value.path),
            std::move(value.digest),         value.size_bytes,
            std::move(value.origin_call_id), std::move(value.coverage)};
}
ir::SnapshotRef history_ref(snapshots::Ref value) {
    return {std::move(value.id), std::move(value.path),   std::move(value.digest),
            value.size,          std::move(value.origin), std::move(value.coverage)};
}
PassiveModuleFault snapshot_failure(PassiveStage stage, snapshots::Code code) {
    return clock_failure(stage, 200 + static_cast<int>(code));
}
class ExecutionClockPort final : public Port {
    execution::OwnerCell<logical::Store> owner_;
    std::unique_ptr<execution::OwnerCell<snapshots::Ledger>> snapshots_;
    SnapshotCustodyFacts protected_history_;
    std::vector<SnapshotHistoryRecord> history_records_;
    std::set<std::string, std::less<>> pending_retirements_;

  public:
    bool has_snapshot_records() const noexcept override {
        return bool(snapshots_);
    }
    std::size_t pending_snapshot_retirements() const noexcept override {
        return pending_retirements_.size();
    }
    SnapshotCustodyFacts protected_snapshot_history() const override {
        return protected_history_;
    }
    std::vector<SnapshotHistoryRecord> snapshot_history_records() const override {
        return history_records_;
    }
    PassiveOutcome<p::ModuleContribution> capture() override {
        auto bundle = owner_.read([](logical::Store const& owner) { return owner.bundle(); });
        if (bundle.code != logical::Code::ok)
            return clock_failure(PassiveStage::capture, static_cast<int>(bundle.code));
        std::vector<ir::SnapshotRef> refs;
        if (snapshots_) {
            auto captured = snapshots_->read(
                [](snapshots::Ledger const& ledger) { return ledger.references(); });
            if (captured.code != snapshots::Code::ok)
                return snapshot_failure(PassiveStage::capture, captured.code);
            refs.reserve(captured.value.size());
            for (auto& ref : captured.value)
                refs.push_back(history_ref(std::move(ref)));
        }
        auto packed = p::encode_value(
            clock::encode(std::move(bundle.value), std::move(refs), pending_retirements_));
        if (!packed.failure.ok())
            return failure("execution", PassiveStage::capture, packed.failure);
        return p::ModuleContribution{"execution", "2", {std::move(packed.value)}};
    }
    std::optional<PassiveModuleFault> install(clock::Restored restored,
                                              SnapshotRecoveryFacts facts) {
        auto code =
            owner_.write([value = std::move(restored.logical)](logical::Store& owner) mutable {
                auto prepared = owner.prepare(std::move(value));
                if (prepared.code != logical::Code::ok)
                    return prepared.code;
                return owner.install(prepared.value).code;
            });
        if (code != logical::Code::ok)
            return clock_failure(PassiveStage::install, static_cast<int>(code));
        if (restored.references.empty() && facts.original.empty() && facts.history.empty())
            return {};
        if (facts.root.empty())
            return clock_failure(PassiveStage::prepare,
                                 static_cast<int>(clock::Code::requires_result_owner));
        auto ledger = std::make_unique<execution::OwnerCell<snapshots::Ledger>>(
            std::move(facts.root), "resident-passive");
        // Restore the complete authenticated inventory (including old records
        // which may become unreferenced during interrupted-turn repair).
        // No read, preview, capture, sweep or reap capability is mounted.
        std::vector<snapshots::Ref> incoming;
        incoming.reserve(restored.references.size() + facts.original.size());
        for (auto& ref : restored.references)
            incoming.push_back(ledger_ref(std::move(ref)));
        for (auto& ref : facts.original)
            incoming.push_back(ledger_ref(std::move(ref)));
        snapshots::Transfer binding;
        SnapshotCustodyFacts protected_history{facts.table};
        auto history_records = facts.history;
        for (auto& row : facts.history) {
            if (!facts.table || !row.token ||
                !protected_history.turns.emplace(row.turn, row.token).second)
                return snapshot_failure(PassiveStage::install, snapshots::Code::invalid);
            snapshots::OwnerUpdate update{
                {snapshots::OwnerKind::history, "pal:resident", std::move(row.turn)}, {}};
            update.refs.reserve(row.references.size());
            for (auto& ref : row.references) {
                // A debt ID cannot simultaneously be a current history owner.
                if (restored.pending_retirements.contains(ref.snapshot_id))
                    return snapshot_failure(PassiveStage::install, snapshots::Code::conflict);
                protected_history.references.insert_or_assign(ref.snapshot_id, ref);
                incoming.push_back(ledger_ref(ref));
                update.refs.push_back(ledger_ref(std::move(ref)));
            }
            binding.successors.push_back(std::move(update));
        }
        auto admitted =
            ledger->write([incoming = std::move(incoming),
                           binding = std::move(binding)](snapshots::Ledger& owner) mutable {
                auto restored = owner.restore(std::move(incoming));
                if (restored.code != snapshots::Code::ok)
                    return restored.code;
                return owner.transfer(std::move(binding)).code;
            });
        if (admitted != snapshots::Code::ok)
            return snapshot_failure(PassiveStage::install, admitted);
        snapshots_ = std::move(ledger);
        protected_history_ = std::move(protected_history);
        history_records_ = std::move(history_records);
        pending_retirements_ = std::move(restored.pending_retirements);
        return {};
    }
    std::optional<PassiveModuleFault> finish_restore() override {
        if (!snapshots_)
            return {};
        auto result = snapshots_->write([](snapshots::Ledger& owner) {
            auto disabled = owner.disable();
            if (disabled.code != snapshots::Code::ok)
                return disabled.code;
            return owner.finish_restore().code;
        });
        if (result != snapshots::Code::ok)
            return snapshot_failure(PassiveStage::finish, result);
        return {};
    }
    std::optional<PassiveModuleFault> retire_results(std::vector<std::string> ids) override {
        auto retired = owner_.write([ids = std::move(ids)](logical::Store& owner) mutable {
            return owner.retire_results({"pal:resident", std::move(ids)});
        });
        if (retired.code != logical::Code::ok)
            return clock_failure(PassiveStage::prepare, static_cast<int>(retired.code));
        return {};
    }
    std::optional<PassiveModuleFault> record_user(std::string turn) override {
        auto result = owner_.write([turn = std::move(turn)](logical::Store& owner) {
            return owner.begin_turn({turn, {"pal:resident", turn, 5}}).code;
        });
        if (result != logical::Code::ok)
            return clock_failure(PassiveStage::install, static_cast<int>(result));
        return {};
    }
};
class PreparedClock final : public PreparedPort {
    clock::Restored value_;
    SnapshotRecoveryFacts facts_;

  public:
    explicit PreparedClock(clock::Restored value, SnapshotRecoveryFacts facts)
        : value_(std::move(value)), facts_(std::move(facts)) {}
    PassiveOutcome<std::unique_ptr<Port>> install() override {
        auto port = std::make_unique<ExecutionClockPort>();
        if (auto failed = port->install(std::move(value_), std::move(facts_)))
            return std::move(*failed);
        return std::unique_ptr<Port>(std::move(port));
    }
};
Preparation prepare_clock(std::optional<p::ModuleContribution> input,
                          SnapshotRecoveryFacts const& facts) {
    clock::Restored restored;
    if (input) {
        if (input->schema_version != "2")
            return failure("execution", PassiveStage::prepare,
                           p::manifest::Code::unsupported_schema);
        auto decoded = p::decode_value(std::move(input->payload.bytes));
        if (!decoded.failure.ok())
            return failure("execution", PassiveStage::decode, decoded.failure);
        auto value = clock::decode(std::move(decoded.value));
        if (auto* error = std::get_if<clock::Code>(&value))
            return clock_failure(PassiveStage::prepare, 100 + static_cast<int>(*error));
        restored = std::get<clock::Restored>(std::move(value));
    }
    if (facts.root.empty() &&
        (!restored.references.empty() || !facts.original.empty() || !facts.history.empty()))
        return clock_failure(PassiveStage::prepare,
                             static_cast<int>(clock::Code::requires_result_owner));
    return std::unique_ptr<PreparedPort>(
        std::make_unique<PreparedClock>(std::move(restored), facts));
}
}

class PassiveCheckpointPlan::Impl {
  public:
    const std::thread::id thread = std::this_thread::get_id();
    std::vector<Binding> bindings;
    std::vector<std::string> identities;
    std::string snapshot_root;
};
class PassiveCheckpointModules::Impl {
  public:
    const std::thread::id thread = std::this_thread::get_id();
    std::vector<Slot> slots;
    std::vector<std::string> identities;
};
PassiveCheckpointPlan::PassiveCheckpointPlan(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
PassiveCheckpointPlan::~PassiveCheckpointPlan() = default;
PassiveCheckpointModules::PassiveCheckpointModules(std::unique_ptr<Impl> impl)
    : impl_(std::move(impl)) {}
PassiveCheckpointModules::~PassiveCheckpointModules() = default;

PassiveOutcome<std::unique_ptr<PassiveCheckpointPlan>>
PassiveCheckpointPlan::bind(std::vector<p::manifest::Module> declared, std::string snapshot_root) {
    auto plan = std::make_unique<Impl>();
    plan->snapshot_root = std::move(snapshot_root);
    std::set<std::string> seen;
    for (auto& declaration : declared) {
        if (declaration.id == "memory")
            continue;
        if (!seen.insert(declaration.id).second)
            return failure(std::move(declaration.id), PassiveStage::bind,
                           p::manifest::Code::duplicate_module);
        if (declaration.id == "checklist") {
            if (declaration.schema != "1")
                return failure(std::move(declaration.id), PassiveStage::bind,
                               p::manifest::Code::unsupported_schema);
            plan->bindings.push_back({std::move(declaration), prepare_checklist});
        } else if (declaration.id == "execution") {
            if (declaration.schema != "2")
                return failure(std::move(declaration.id), PassiveStage::bind,
                               p::manifest::Code::unsupported_schema);
            plan->bindings.push_back({std::move(declaration), prepare_clock});
        } else
            return failure(std::move(declaration.id), PassiveStage::bind,
                           p::manifest::Code::module_set);
    }
    std::sort(plan->bindings.begin(), plan->bindings.end(), [](auto const& a, auto const& b) {
        return a.declaration.order == b.declaration.order
                   ? a.declaration.id < b.declaration.id
                   : a.declaration.order < b.declaration.order;
    });
    for (auto const& binding : plan->bindings)
        plan->identities.push_back(binding.declaration.id);
    return std::unique_ptr<PassiveCheckpointPlan>(new PassiveCheckpointPlan(std::move(plan)));
}

PassiveOutcome<std::unique_ptr<PassiveCheckpointModules>>
PassiveCheckpointPlan::restore(p::Bytes shell, bool existed, std::vector<ir::SnapshotRef> original,
                               std::vector<SnapshotHistoryRecord> history, std::uint64_t table) {
    if (impl_->thread != std::this_thread::get_id())
        return failure("", PassiveStage::transaction, tx::Code::wrong_owner);
    if ((!original.empty() || !history.empty()) &&
        std::ranges::find(impl_->identities, "execution") == impl_->identities.end())
        return clock_failure(PassiveStage::prepare,
                             static_cast<int>(clock::Code::requires_result_owner));
    SnapshotRecoveryFacts facts{impl_->snapshot_root, table, std::move(original),
                                std::move(history)};
    auto candidate = std::make_unique<PassiveCheckpointModules::Impl>();
    candidate->identities = impl_->identities;
    for (auto const& binding : impl_->bindings)
        candidate->slots.push_back({binding.declaration.id, binding.declaration.schema, {}, {}});
    p::Json records;
    if (existed && !candidate->slots.empty()) {
        auto decoded = p::decode_value(std::move(shell));
        if (!decoded.failure.ok())
            return failure("", PassiveStage::decode, decoded.failure);
        if (!decoded.value.is_object() || !decoded.value.contains("modules") ||
            !decoded.value["modules"].is_object())
            return failure("", PassiveStage::decode, p::manifest::Code::invalid_payload);
        records = std::move(decoded.value["modules"]);
    }
    // This transaction sequences only the auxiliary graph. Memory's real
    // preparation and journal receipt remain with its actual owner. No
    // synthetic Memory receipt is issued here.
    tx::Transaction transaction({tx::Mode::restore, candidate->identities});
    for (;;) {
        auto step = transaction.next();
        if (step.code != tx::Code::ok)
            return transaction_fault(step, step.code);
        if (step.action == tx::Action::done)
            return std::unique_ptr<PassiveCheckpointModules>(
                new PassiveCheckpointModules(std::move(candidate)));
        if (step.index >= candidate->slots.size() || step.module != candidate->slots[step.index].id)
            return transaction_fault(step, tx::Code::invalid);
        auto& slot = candidate->slots[step.index];
        std::optional<PassiveModuleFault> refused;
        switch (step.action) {
        case tx::Action::prepare: {
            std::optional<p::ModuleContribution> input;
            if (existed) {
                auto found = records.find(slot.id);
                if (found == records.end() || !found->is_object() ||
                    !found->contains("schema_version") || !(*found)["schema_version"].is_string() ||
                    !found->contains("payload")) {
                    refused =
                        failure(slot.id, PassiveStage::prepare, p::manifest::Code::invalid_payload);
                    break;
                }
                auto packed = p::encode_value((*found)["payload"]);
                if (!packed.failure.ok()) {
                    refused = failure(slot.id, PassiveStage::prepare, packed.failure);
                    break;
                }
                input.emplace(p::ModuleContribution{slot.id,
                                                    (*found)["schema_version"].get<std::string>(),
                                                    {std::move(packed.value)}});
            }
            auto prepared = impl_->bindings[step.index].prepare(std::move(input), facts);
            if (auto* failed = std::get_if<PassiveModuleFault>(&prepared))
                refused = std::move(*failed);
            else
                slot.prepared = std::get<std::unique_ptr<PreparedPort>>(std::move(prepared));
            if (!refused && !slot.prepared)
                refused = transaction_fault(step, tx::Code::invalid);
            break;
        }
        case tx::Action::install: {
            if (!slot.prepared || slot.owner)
                return transaction_fault(step, tx::Code::invalid);
            auto prepared = std::move(slot.prepared);
            auto installed = prepared->install();
            if (auto* failed = std::get_if<PassiveModuleFault>(&installed))
                refused = std::move(*failed);
            else
                slot.owner = std::get<std::unique_ptr<Port>>(std::move(installed));
            if (!refused && !slot.owner)
                refused = transaction_fault(step, tx::Code::invalid);
            break;
        }
        case tx::Action::finish:
            if (!slot.owner)
                return transaction_fault(step, tx::Code::invalid);
            refused = slot.owner->finish_restore();
            break;
        default:
            return transaction_fault(step, tx::Code::invalid);
        }
        if (auto fault = settle(transaction, std::move(step), std::move(refused)))
            return std::move(*fault);
    }
}

std::optional<PassiveModuleFault>
PassiveCheckpointPlan::bind_turn_captures(PassiveCheckpointModules& current, std::uint64_t table,
                                          SnapshotHistoryRecord incoming) {
    if (impl_->thread != std::this_thread::get_id() || current.impl_->thread != impl_->thread ||
        current.impl_->identities != impl_->identities)
        return failure("execution", PassiveStage::prepare, tx::Code::wrong_owner);
    auto slot = std::ranges::find(current.impl_->slots, "execution", &Slot::id);
    if (slot == current.impl_->slots.end() || !slot->owner || !table || !incoming.token ||
        incoming.turn.empty() || incoming.references.empty())
        return failure("execution", PassiveStage::prepare, tx::Code::invalid);
    auto previous = slot->owner->protected_snapshot_history();
    if (previous.table && previous.table != table)
        return snapshot_failure(PassiveStage::prepare, snapshots::Code::stale);
    auto rows = slot->owner->snapshot_history_records();
    auto prior = std::ranges::find(rows, incoming.turn, &SnapshotHistoryRecord::turn);
    if (prior != rows.end() && (prior->references.size() > incoming.references.size() ||
                                !std::equal(prior->references.begin(), prior->references.end(),
                                            incoming.references.begin(), same_snapshot_content)))
        return snapshot_failure(PassiveStage::prepare, snapshots::Code::conflict);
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
        auto const& id = incoming.references[i].snapshot_id;
        if (!seen.insert(id).second || ((prior == rows.end() || i >= prior->references.size()) &&
                                        previous.references.contains(id)))
            return snapshot_failure(PassiveStage::prepare, snapshots::Code::conflict);
    }
    if (prior != rows.end())
        *prior = std::move(incoming);
    else
        rows.push_back(std::move(incoming));
    auto current_clock = slot->owner->capture();
    if (auto* error = std::get_if<PassiveModuleFault>(&current_clock))
        return std::move(*error);
    auto prepared = prepare_clock(std::get<p::ModuleContribution>(std::move(current_clock)),
                                  {impl_->snapshot_root, table, {}, std::move(rows)});
    if (auto* error = std::get_if<PassiveModuleFault>(&prepared))
        return std::move(*error);
    auto installed = std::get<std::unique_ptr<PreparedPort>>(prepared)->install();
    if (auto* error = std::get_if<PassiveModuleFault>(&installed))
        return std::move(*error);
    auto candidate = std::get<std::unique_ptr<Port>>(std::move(installed));
    if (auto error = candidate->finish_restore())
        return error;
    slot->owner = std::move(candidate);
    return {};
}

PassiveOutcome<PassiveRetirementCandidate>
PassiveCheckpointPlan::prepare_result_retirement(PassiveCheckpointModules& current,
                                                 history::LogicalResultCut cut) {
    if (impl_->thread != std::this_thread::get_id() || current.impl_->thread != impl_->thread ||
        current.impl_->identities != impl_->identities)
        return failure("execution", PassiveStage::prepare, tx::Code::wrong_owner);
    if (std::ranges::find(impl_->identities, "execution") == impl_->identities.end())
        return clock_failure(PassiveStage::prepare,
                             static_cast<int>(clock::Code::requires_result_owner));
    if (current.has_snapshot_records())
        return clock_failure(PassiveStage::prepare,
                             static_cast<int>(clock::Code::requires_result_owner));
    p::Bytes shell;
    PassiveContributions source;
    if (cut.whole) {
        // Compact is a cold transaction. Clone the passive contribution through
        // its real generated restore path, preserving unrelated checklist and
        // logical lifetime data. No new physical or tool route is constructed.
        auto captured = current.capture();
        if (auto* refused = std::get_if<PassiveModuleFault>(&captured))
            return std::move(*refused);
        source = std::get<PassiveContributions>(std::move(captured));
        p::Json records = p::Json::object();
        for (auto const& row : source) {
            auto decoded = p::decode_value(row.payload.bytes);
            if (!decoded.failure.ok())
                return failure(row.module_id, PassiveStage::decode, decoded.failure);
            records.emplace(row.module_id, p::Json{{"schema_version", row.schema_version},
                                                   {"payload", std::move(decoded.value)}});
        }
        auto encoded = p::encode_value(p::Json{{"modules", std::move(records)}});
        if (!encoded.failure.ok())
            return failure("execution", PassiveStage::prepare, encoded.failure);
        shell = std::move(encoded.value);
    }
    auto restored = restore(std::move(shell), cut.whole.has_value());
    if (auto* refused = std::get_if<PassiveModuleFault>(&restored))
        return std::move(*refused);
    auto candidate = std::get<std::unique_ptr<PassiveCheckpointModules>>(std::move(restored));
    auto found = std::ranges::find(candidate->impl_->slots, "execution", &Slot::id);
    if (found == candidate->impl_->slots.end() || !found->owner)
        return failure("execution", PassiveStage::prepare, tx::Code::invalid);
    if (cut.whole)
        if (auto refused = found->owner->retire_results(cut.removed))
            return std::move(*refused);
    auto captured = candidate->capture();
    if (auto* refused = std::get_if<PassiveModuleFault>(&captured))
        return std::move(*refused);
    auto contributions = std::get<PassiveContributions>(std::move(captured));
    auto contribution =
        std::ranges::find(contributions, "execution", &p::ModuleContribution::module_id);
    if (contribution == contributions.end() || contribution->schema_version != "2")
        return failure("execution", PassiveStage::prepare, tx::Code::invalid);
    std::array<unsigned char, SHA256_DIGEST_LENGTH> digest{};
    if (!SHA256(contribution->payload.bytes.data(), contribution->payload.bytes.size(),
                digest.data()))
        return failure("execution", PassiveStage::prepare, tx::Code::invalid);
    return PassiveRetirementCandidate{std::move(candidate), std::move(contributions),
                                      LogicalRetirementProof(std::move(cut), digest),
                                      std::move(source)};
}

PassiveOutcome<PassiveRetirementCandidate>
PassiveCheckpointPlan::prepare_snapshot_compact(PassiveCheckpointModules& current,
                                                history::LogicalResultCut logical_cut,
                                                SnapshotCompactCut cut) {
    if (impl_->thread != std::this_thread::get_id() || current.impl_->thread != impl_->thread ||
        current.impl_->identities != impl_->identities)
        return failure("execution", PassiveStage::prepare, tx::Code::wrong_owner);
    if (!logical_cut.whole || *logical_cut.whole != cut.whole || !cut.whole || !logical_cut.table ||
        cut.before.table != logical_cut.table || cut.after.table != logical_cut.table ||
        !current.has_snapshot_records())
        return failure("execution", PassiveStage::prepare, tx::Code::invalid);
    auto found = std::ranges::find(current.impl_->slots, "execution", &Slot::id);
    if (found == current.impl_->slots.end() || !found->owner)
        return failure("execution", PassiveStage::prepare, tx::Code::invalid);
    auto protected_history = found->owner->protected_snapshot_history();
    if (protected_history.references.empty() && protected_history.turns.empty())
        protected_history.table = cut.before.table;
    if (!same_snapshot_custody(protected_history, cut.before))
        return snapshot_failure(PassiveStage::prepare, snapshots::Code::stale);
    auto retained = found->owner->snapshot_history_records();
    std::erase_if(retained, [&](auto const& row) { return !cut.after.turns.contains(row.turn); });
    SnapshotCustodyFacts retained_facts{cut.after.table};
    for (auto const& row : retained) {
        if (!retained_facts.turns.emplace(row.turn, row.token).second)
            return snapshot_failure(PassiveStage::prepare, snapshots::Code::conflict);
        for (auto const& ref : row.references) {
            auto [prior, inserted] = retained_facts.references.emplace(ref.snapshot_id, ref);
            if (!inserted && !same_snapshot_content(prior->second, ref))
                return snapshot_failure(PassiveStage::prepare, snapshots::Code::conflict);
        }
    }
    if (!same_snapshot_custody(retained_facts, cut.after))
        return snapshot_failure(PassiveStage::prepare, snapshots::Code::stale);
    auto captured = current.capture();
    if (auto* refused = std::get_if<PassiveModuleFault>(&captured))
        return std::move(*refused);
    auto source = std::get<PassiveContributions>(std::move(captured));
    p::Json records = p::Json::object();
    std::size_t pending_count{};
    for (auto const& part : source) {
        auto decoded = p::decode_value(part.payload.bytes);
        if (!decoded.failure.ok())
            return failure(part.module_id, PassiveStage::decode, decoded.failure);
        if (part.module_id == "execution") {
            auto value = clock::decode(std::move(decoded.value));
            auto* actual = std::get_if<clock::Restored>(&value);
            if (!actual)
                return failure("execution", PassiveStage::prepare, tx::Code::invalid);
            for (auto const& [id, ref] : cut.before.references) {
                auto existing =
                    std::ranges::find(actual->references, id, &ir::SnapshotRef::snapshot_id);
                if (existing == actual->references.end() ||
                    !same_snapshot_content(*existing, ref) ||
                    actual->pending_retirements.contains(id))
                    return snapshot_failure(PassiveStage::prepare, snapshots::Code::conflict);
                if (!cut.after.references.contains(id))
                    actual->pending_retirements.insert(id);
            }
            pending_count = actual->pending_retirements.size();
            decoded.value = clock::encode(std::move(actual->logical), std::move(actual->references),
                                          std::move(actual->pending_retirements));
        }
        records.emplace(part.module_id, p::Json{{"schema_version", part.schema_version},
                                                {"payload", std::move(decoded.value)}});
    }
    auto encoded = p::encode_value(p::Json{{"modules", std::move(records)}});
    if (!encoded.failure.ok())
        return failure("execution", PassiveStage::prepare, encoded.failure);
    auto restored =
        restore(std::move(encoded.value), true, {}, std::move(retained), cut.after.table);
    if (auto* refused = std::get_if<PassiveModuleFault>(&restored))
        return std::move(*refused);
    auto candidate = std::get<std::unique_ptr<PassiveCheckpointModules>>(std::move(restored));
    auto slot = std::ranges::find(candidate->impl_->slots, "execution", &Slot::id);
    if (slot == candidate->impl_->slots.end() || !slot->owner ||
        candidate->pending_snapshot_retirements() != pending_count)
        return failure("execution", PassiveStage::prepare, tx::Code::invalid);
    if (auto refused = slot->owner->retire_results(logical_cut.removed))
        return std::move(*refused);
    auto successor = candidate->capture();
    if (auto* refused = std::get_if<PassiveModuleFault>(&successor))
        return std::move(*refused);
    auto values = std::get<PassiveContributions>(std::move(successor));
    auto execution = std::ranges::find(values, "execution", &p::ModuleContribution::module_id);
    if (execution == values.end() || execution->schema_version != "2")
        return failure("execution", PassiveStage::prepare, tx::Code::invalid);
    SnapshotContributionDigest digest{};
    if (!SHA256(execution->payload.bytes.data(), execution->payload.bytes.size(), digest.data()))
        return failure("execution", PassiveStage::prepare, tx::Code::invalid);
    return PassiveRetirementCandidate{std::move(candidate), std::move(values),
                                      LogicalRetirementProof(std::move(logical_cut), digest),
                                      std::move(source),
                                      SnapshotCompactProof(std::move(cut), digest)};
}

PassiveOutcome<PassiveSnapshotResetCandidate>
PassiveCheckpointPlan::prepare_snapshot_reset(PassiveCheckpointModules& current,
                                              history::LogicalResultCut cut) {
    if (impl_->thread != std::this_thread::get_id() || current.impl_->thread != impl_->thread ||
        current.impl_->identities != impl_->identities)
        return failure("execution", PassiveStage::prepare, tx::Code::wrong_owner);
    if (cut.whole || !cut.table || !current.has_snapshot_records())
        return failure("execution", PassiveStage::prepare, tx::Code::invalid);
    auto found = std::ranges::find(current.impl_->slots, "execution", &Slot::id);
    if (found == current.impl_->slots.end() || !found->owner)
        return failure("execution", PassiveStage::prepare, tx::Code::invalid);
    auto source = found->owner->protected_snapshot_history();
    if (!source.references.empty() && source.table != cut.table)
        return snapshot_failure(PassiveStage::prepare, snapshots::Code::stale);
    source.table = cut.table;
    auto captured = found->owner->capture();
    if (auto* failed = std::get_if<PassiveModuleFault>(&captured))
        return std::move(*failed);
    auto old = std::get<p::ModuleContribution>(std::move(captured));
    auto decoded = p::decode_value(std::move(old.payload.bytes));
    if (!decoded.failure.ok())
        return failure("execution", PassiveStage::decode, decoded.failure);
    auto value = clock::decode(std::move(decoded.value));
    auto* actual = std::get_if<clock::Restored>(&value);
    if (!actual || actual->references.empty())
        return failure("execution", PassiveStage::prepare, tx::Code::invalid);
    auto pending = std::move(actual->pending_retirements);
    for (auto const& [id, ref] : source.references) {
        auto existing = std::ranges::find(actual->references, id, &ir::SnapshotRef::snapshot_id);
        if (existing == actual->references.end() || !same_snapshot_content(*existing, ref))
            return snapshot_failure(PassiveStage::prepare, snapshots::Code::conflict);
        pending.insert(id);
    }
    auto pending_count = pending.size();
    // Preserve every physical record. Only the history-owned subset is
    // transferred to explicit durable retirement debt. Unbound records
    // never become cleanup authority merely because the user reset L1.
    auto empty = restore({}, false);
    if (auto* failed = std::get_if<PassiveModuleFault>(&empty))
        return std::move(*failed);
    auto fresh = std::get<std::unique_ptr<PassiveCheckpointModules>>(std::move(empty));
    auto contributions = fresh->capture();
    if (auto* failed = std::get_if<PassiveModuleFault>(&contributions))
        return std::move(*failed);
    p::Json records = p::Json::object();
    for (auto& row : std::get<PassiveContributions>(contributions)) {
        if (row.module_id == "execution") {
            records.emplace(row.module_id,
                            p::Json{{"schema_version", row.schema_version},
                                    {"payload", clock::encode({}, std::move(actual->references),
                                                              std::move(pending))}});
        } else {
            auto payload = p::decode_value(std::move(row.payload.bytes));
            if (!payload.failure.ok())
                return failure(row.module_id, PassiveStage::decode, payload.failure);
            records.emplace(row.module_id, p::Json{{"schema_version", row.schema_version},
                                                   {"payload", std::move(payload.value)}});
        }
    }
    auto shell = p::encode_value(p::Json{{"modules", std::move(records)}});
    if (!shell.failure.ok())
        return failure("execution", PassiveStage::prepare, shell.failure);
    auto restored = restore(std::move(shell.value), true);
    if (auto* failed = std::get_if<PassiveModuleFault>(&restored))
        return std::move(*failed);
    auto candidate = std::get<std::unique_ptr<PassiveCheckpointModules>>(std::move(restored));
    auto successor = candidate->capture();
    if (auto* failed = std::get_if<PassiveModuleFault>(&successor))
        return std::move(*failed);
    auto values = std::get<PassiveContributions>(std::move(successor));
    auto execution = std::ranges::find(values, "execution", &p::ModuleContribution::module_id);
    if (execution == values.end() || execution->schema_version != "2" ||
        candidate->pending_snapshot_retirements() != pending_count)
        return failure("execution", PassiveStage::prepare, tx::Code::invalid);
    SnapshotContributionDigest digest{};
    if (!SHA256(execution->payload.bytes.data(), execution->payload.bytes.size(), digest.data()))
        return failure("execution", PassiveStage::prepare, tx::Code::invalid);
    return PassiveSnapshotResetCandidate{
        std::move(candidate), std::move(values), LogicalRetirementProof(std::move(cut), digest),
        SnapshotResetProof(std::move(source), digest, pending_count)};
}

// Prepare the exact acknowledgement graph without publishing anything.
// The physical effect and journal commit must join before replacing the
// live graph. Current History bindings and unrelated module state survive.
PassiveOutcome<PassiveSnapshotCleanupCandidate>
PassiveCheckpointPlan::prepare_snapshot_cleanup(PassiveCheckpointModules& current) {
    if (impl_->thread != std::this_thread::get_id() || current.impl_->thread != impl_->thread ||
        current.impl_->identities != impl_->identities)
        return failure("execution", PassiveStage::prepare, tx::Code::wrong_owner);
    auto found = std::ranges::find(current.impl_->slots, "execution", &Slot::id);
    if (found == current.impl_->slots.end() || !found->owner ||
        !found->owner->pending_snapshot_retirements())
        return failure("execution", PassiveStage::prepare, tx::Code::invalid);
    auto history = found->owner->protected_snapshot_history();
    auto history_rows = found->owner->snapshot_history_records();
    auto captured = current.capture();
    if (auto* refused = std::get_if<PassiveModuleFault>(&captured))
        return std::move(*refused);
    p::Bytes source;
    std::vector<ir::SnapshotRef> retired;
    p::Json records = p::Json::object();
    for (auto& part : std::get<PassiveContributions>(captured)) {
        auto payload = p::decode_value(part.payload.bytes);
        if (!payload.failure.ok())
            return failure(part.module_id, PassiveStage::decode, payload.failure);
        if (part.module_id == "execution") {
            source = std::move(part.payload.bytes);
            auto decoded = clock::decode(std::move(payload.value));
            auto* actual = std::get_if<clock::Restored>(&decoded);
            if (!actual ||
                actual->pending_retirements.size() != found->owner->pending_snapshot_retirements())
                return failure("execution", PassiveStage::prepare, tx::Code::invalid);
            std::vector<ir::SnapshotRef> retained;
            for (auto& ref : actual->references) {
                if (!actual->pending_retirements.contains(ref.snapshot_id))
                    retained.push_back(std::move(ref));
                else {
                    if (history.references.contains(ref.snapshot_id))
                        return snapshot_failure(PassiveStage::prepare, snapshots::Code::conflict);
                    retired.push_back(std::move(ref));
                }
            }
            if (retired.size() != actual->pending_retirements.size())
                return failure("execution", PassiveStage::prepare, tx::Code::invalid);
            payload.value = clock::encode(std::move(actual->logical), std::move(retained));
        }
        records.emplace(part.module_id, p::Json{{"schema_version", part.schema_version},
                                                {"payload", std::move(payload.value)}});
    }
    if (source.empty() || retired.empty())
        return failure("execution", PassiveStage::prepare, tx::Code::invalid);
    auto shell = p::encode_value(p::Json{{"modules", std::move(records)}});
    if (!shell.failure.ok())
        return failure("execution", PassiveStage::prepare, shell.failure);
    auto restored =
        restore(std::move(shell.value), true, {}, std::move(history_rows), history.table);
    if (auto* refused = std::get_if<PassiveModuleFault>(&restored))
        return std::move(*refused);
    auto candidate = std::get<std::unique_ptr<PassiveCheckpointModules>>(std::move(restored));
    auto successor = candidate->capture();
    if (auto* refused = std::get_if<PassiveModuleFault>(&successor))
        return std::move(*refused);
    auto values = std::get<PassiveContributions>(std::move(successor));
    auto execution = std::ranges::find(values, "execution", &p::ModuleContribution::module_id);
    if (execution == values.end() || execution->schema_version != "2" ||
        candidate->pending_snapshot_retirements())
        return failure("execution", PassiveStage::prepare, tx::Code::invalid);
    return PassiveSnapshotCleanupCandidate{
        std::move(candidate),
        p::snapshot_retirement::Plan(std::move(source), std::move(execution->payload.bytes),
                                     std::move(retired))};
}

PassiveOutcome<std::optional<ChecklistFacts>> PassiveCheckpointModules::checklist_facts() const {
    if (impl_->thread != std::this_thread::get_id())
        return failure("checklist", PassiveStage::observe, tx::Code::wrong_owner);
    for (auto const& slot : impl_->slots) {
        if (slot.id != "checklist")
            continue;
        if (!slot.owner)
            return failure(slot.id, PassiveStage::observe, tx::Code::invalid);
        auto facts = slot.owner->checklist_facts();
        if (auto* value = std::get_if<std::optional<ChecklistFacts>>(&facts); value && !*value)
            return failure(slot.id, PassiveStage::observe, tx::Code::invalid);
        return facts;
    }
    return std::optional<ChecklistFacts>{};
}

std::optional<PassiveModuleFault> PassiveCheckpointModules::record_user(std::string turn) {
    if (impl_->thread != std::this_thread::get_id())
        return failure("", PassiveStage::transaction, tx::Code::wrong_owner);
    for (auto& slot : impl_->slots) {
        if (slot.id != "execution")
            continue;
        if (!slot.owner)
            return failure(slot.id, PassiveStage::transaction, tx::Code::invalid);
        return slot.owner->record_user(std::move(turn));
    }
    return {};
}

bool PassiveCheckpointModules::has_snapshot_records() const noexcept {
    if (impl_->thread != std::this_thread::get_id())
        return true;
    for (auto const& slot : impl_->slots)
        if (slot.id == "execution" && (!slot.owner || slot.owner->has_snapshot_records()))
            return true;
    return false;
}
std::size_t PassiveCheckpointModules::pending_snapshot_retirements() const noexcept {
    if (impl_->thread != std::this_thread::get_id())
        return 0;
    for (auto const& slot : impl_->slots)
        if (slot.id == "execution" && slot.owner)
            return slot.owner->pending_snapshot_retirements();
    return 0;
}
PassiveOutcome<PassiveContributions> PassiveCheckpointModules::capture() {
    auto result = capture_checkpoint();
    if (auto* refused = std::get_if<PassiveModuleFault>(&result))
        return std::move(*refused);
    return std::get<PassiveCheckpointCapture>(std::move(result)).values;
}
PassiveOutcome<PassiveCheckpointCapture> PassiveCheckpointModules::capture_checkpoint() {
    if (impl_->thread != std::this_thread::get_id())
        return failure("", PassiveStage::transaction, tx::Code::wrong_owner);
    PassiveCheckpointCapture result;
    result.values.reserve(impl_->slots.size());
    tx::Transaction transaction({tx::Mode::capture, impl_->identities});
    for (;;) {
        auto step = transaction.next();
        if (step.code != tx::Code::ok)
            return transaction_fault(step, step.code);
        if (step.action == tx::Action::done)
            return result;
        if (step.action != tx::Action::capture || step.index >= impl_->slots.size() ||
            step.module != impl_->slots[step.index].id)
            return transaction_fault(step, tx::Code::invalid);
        auto& slot = impl_->slots[step.index];
        if (!slot.owner)
            return transaction_fault(step, tx::Code::invalid);
        auto captured = slot.owner->capture();
        std::optional<PassiveModuleFault> refused;
        if (auto* failed = std::get_if<PassiveModuleFault>(&captured))
            refused = std::move(*failed);
        else {
            auto part = std::get<p::ModuleContribution>(std::move(captured));
            if (part.module_id != slot.id)
                refused = failure(slot.id, PassiveStage::capture, p::manifest::Code::module_set);
            else if (part.schema_version != slot.schema)
                refused =
                    failure(slot.id, PassiveStage::capture, p::manifest::Code::unsupported_schema);
            else {
                auto history = slot.owner->protected_snapshot_history();
                if (!history.references.empty()) {
                    std::array<unsigned char, SHA256_DIGEST_LENGTH> digest{};
                    if (slot.id != "execution" || result.snapshots ||
                        !SHA256(part.payload.bytes.data(), part.payload.bytes.size(),
                                digest.data()))
                        refused = failure(slot.id, PassiveStage::capture, tx::Code::invalid);
                    else
                        result.snapshots = SnapshotCustodyProof(std::move(history), digest);
                }
                if (!refused)
                    result.values.push_back(std::move(part));
            }
        }
        if (auto fault = settle(transaction, std::move(step), std::move(refused)))
            return std::move(*fault);
    }
}
}
