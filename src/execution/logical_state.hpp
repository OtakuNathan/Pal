#pragma once
#include <utility>
#include <type_traits>
#include "../include/pal_native/transfer.hpp"
#include "logical_delivery.hpp"
#include "owner_cell.hpp"
#include <memory>
#define SM_DEF "logical_lifetime_phase.inc"
#include "jacquard/machine.hpp"
#define SM_DEF "logical_restore_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::execution::logical {
struct LifetimeMachine final : jacquard::LogicalLifetimePhase::Machine<LifetimeMachine> {

    using Hooks = jacquard::overload<jacquard::no_hook, jacquard::allow_all>;
};
struct RestoreMachine final : jacquard::LogicalRestorePhase::Machine<RestoreMachine> {

    using Hooks = jacquard::overload<jacquard::no_hook, jacquard::allow_all>;
};
static_assert(LifetimeMachine::validate_rulebook());
static_assert(RestoreMachine::validate_rulebook());
enum class Code {
    ok = 0,
    invalid,
    retired,
    missing,
    overflow,
    stale,
    closed,
    full,
    allocation_failed,
    indeterminate,
    unavailable
};
template <class T> struct Receipt {
    Code code;
    T value{};
};
using Status = Receipt<bool>;
struct StoreNumber {
    std::uint64_t value = 0;
    friend auto operator<=>(StoreNumber, StoreNumber) = default;
};
struct CandidateNumber {
    std::uint64_t value = 0;
    friend auto operator<=>(CandidateNumber, CandidateNumber) = default;
};
struct Context {
    std::string session, input;
    Turn turn, retention;
};
struct Begin {
    std::string session, input;
    Turn retention;
};
using Contexts = std::map<std::string, Context, std::less<>>;
struct TurnQuery {
    std::string turn_id;
    Turn retention;
};
struct BeginTurn {
    std::string turn_id;
    Begin input;
};
struct VisibleResults {
    std::string turn_id;
    std::vector<std::string> results;
};

struct FileKey {
    std::string session, file;
};
struct FileQuery {
    std::string session, file, digest;
};
struct GrantQuery {
    FileQuery file;
    std::optional<std::set<std::string, std::less<>>> visible;
};
struct DeliveryRequest {
    std::string session;
    std::optional<Delivery> delivery;
};
struct SnapshotRequest {
    FileQuery file;
    Line total_lines;
    bool complete;
    SnapshotSource source;
};
struct RetireResults {
    std::string session;
    std::vector<std::string> results;
};
struct SessionData {
    std::string id;
    Turn turn = 0, retention = 5;
    std::map<std::string, Turn, std::less<>> inputs;
    Snapshots snapshots;
    Leases leases;
    bool retired = false;
};
using StateData = std::vector<SessionData>;
struct StateBundle {
    StateData sessions;
    Contexts contexts;
};
struct Session {
    LifetimeMachine lifecycle;
    Turn turn = 0, retention = 5;
    std::map<std::string, Turn, std::less<>> inputs;
    Snapshots snapshots;
    Leases leases;
    Session() = default;
    explicit Session(SessionData recovered)
        : turn(recovered.turn), retention(recovered.retention),
          inputs(std::exchange(recovered.inputs, {})),
          snapshots(std::exchange(recovered.snapshots, {})),
          leases(transfer::move(recovered).leases) {}
    [[nodiscard]] bool retired() const noexcept {
        return lifecycle.state() == LifetimeMachine::State::Retired;
    }
    [[nodiscard]] bool retire() noexcept {
        if (!retired() && !lifecycle.dispatch<LifetimeMachine::Event::Retire>())
            return false;
        turn = 0;
        retention = 5;
        inputs.clear();
        snapshots.clear();
        leases.clear();
        return true;
    }
    struct InputPlan {
        Code code;
        bool fresh;
        Turn next;
    };
    InputPlan plan_input(std::string_view key) const {
        if (retired())
            return {Code::retired, false, 0};
        bool fresh = !inputs.contains(key);
        if (fresh && turn == std::numeric_limits<Turn>::max())
            return {Code::overflow, false, 0};
        return {Code::ok, fresh, turn + static_cast<Turn>(fresh)};
    }
    void accept_input(Turn keep, Turn next, std::map<std::string, Turn, std::less<>> prepared) {
        retention = keep;
        if (!prepared.empty()) {
            inputs.insert(prepared.extract(prepared.begin()));
            turn = next;
        }
        expire();
    }
    Context describe(std::string id) const {
        return {transfer::move(id), "", turn, retention};
    }
    struct DeliveryFacts {
        Code code;
        DeliveryPlan plan;
        Context result;
    };
    DeliveryFacts plan_receipt(DeliveryRequest request) const {
        if (retired())
            return {Code::retired, {}, {}};
        auto plan = request.delivery
                        ? prepare_delivery(&*request.delivery, &leases, &snapshots, turn, retention)
                        : DeliveryPlan{DeliveryCode::ok, {}, {}};
        if (plan.code != DeliveryCode::ok)
            return {plan.code == DeliveryCode::overflow ? Code::overflow : Code::invalid, {}, {}};
        return {Code::ok, transfer::move(plan), describe(transfer::move(request).session)};
    }
    Receipt<Snapshot> plan_snapshot(SnapshotRequest q) const {
        if (retired())
            return {Code::retired};
        if (turn > std::numeric_limits<Turn>::max() - retention)
            return {Code::overflow};
        return {Code::ok, Snapshot{std::exchange(q.file.file, {}), std::exchange(q.file.digest, {}),
                                   q.total_lines, q.complete, turn, turn + retention, q.source}};
    }
    void accept_receipt(Leases pending_leases, Snapshots pending_snapshots) {
        if (!pending_leases.empty()) {
            leases.erase(pending_leases.begin()->first);
            leases.insert(pending_leases.extract(pending_leases.begin()));
        }
        if (!pending_snapshots.empty()) {
            snapshots.erase(pending_snapshots.begin()->first);
            snapshots.insert(pending_snapshots.extract(pending_snapshots.begin()));
        }
    }
    void expire() {
        for (auto it = snapshots.begin(); it != snapshots.end();) {
            if (turn >= it->second.expires)
                snapshots.erase(it++);
            else
                ++it;
        }
    }
};
using SessionMap = std::map<std::string, Session, std::less<>>;
class Store {
    LifetimeMachine lifecycle_;
    std::uint64_t revision_ = 0;
    // A validated restore replaces both indexes in one non-throwing publication.
    struct Contents {
        SessionMap sessions;
        Contexts contexts;
    };
    static_assert(std::is_nothrow_move_constructible_v<Contents>);
    std::optional<Contents> current_{std::in_place};
    std::map<std::string, std::vector<std::string>, std::less<>> visible_;
    struct Prepared {
        RestoreMachine lifecycle;
        CandidateNumber id;
        Contents contents;
    };
    std::optional<Prepared> prepared_;
    std::uint64_t next_ = 1;
    // Prepare a missing node off-map. Only this lane can mutate the store.
    // The row stays at one address when its node is transferred into current_->sessions.
    struct SessionSlot {
        SessionMap prepared;
        lease::access::exclusive_access<Session> row;
        static SessionMap stage(SessionMap const* live, std::string_view id) {
            SessionMap staged;
            if (!live->contains(id))
                staged.try_emplace(std::string(id));
            return staged;
        }
        SessionSlot(SessionMap* live, std::string_view id)
            : prepared(stage(live, id)),
              row(lease::access::make_rw(prepared.empty() ? live->find(id)->second
                                                          : prepared.begin()->second)) {}
        void publish(SessionMap* live) {
            if (!prepared.empty())
                live->insert(prepared.extract(prepared.begin()));
        }
    };
    // The owner always validates before publishing a mutation. A prepared
    // restore is detached, and any subsequent mutation invalidates it.
    [[nodiscard]] bool discard() noexcept {
        if (!prepared_)
            return true;
        if (!prepared_->lifecycle.dispatch<RestoreMachine::Event::Discard>())
            return false;
        prepared_.reset();
        return true;
    }
    [[nodiscard]] bool mutating() noexcept {
        if (revision_ == std::numeric_limits<std::uint64_t>::max() || !discard())
            return false;
        ++revision_;
        return true;
    }

  public:
    [[nodiscard]] std::uint64_t revision() const noexcept {
        return revision_;
    }
    template <class R, class F> struct Command {
        F invoke;
    };
    template <class R, class F> R apply(Command<R, F> command) {
        if (retired())
            return {Code::missing};
        return command.invoke(*this);
    }
    template <class R, class F> R query(Command<R, F> command) const {
        if (retired())
            return {Code::missing};
        return command.invoke(*this);
    }
    Code apply(StateBundle bundle) {
        auto prepared = prepare(transfer::move(bundle));
        if (prepared.code != Code::ok)
            return prepared.code;
        return install(prepared.value).code;
    }
    Receipt<std::vector<std::string>> apply(RetireResults request) {
        return retire_results(transfer::move(request));
    }
    Receipt<Context> apply(BeginTurn request) {
        return begin_turn(transfer::move(request));
    }
    [[nodiscard]] bool file_session_live(std::string_view session) const noexcept {
        auto found = current_->sessions.find(session);
        return found != current_->sessions.end() && !found->second.retired();
    }
    [[nodiscard]] Status publish_read(std::uint64_t expected, FileQuery query, Line lines,
                                      bool invalidate_old, bool remember) {
        if (query.session.empty() || query.file.empty() || query.digest.empty() || lines < 0)
            return {Code::invalid};
        if (expected != revision_)
            return {Code::stale};
        if (!file_session_live(query.session))
            return {Code::retired};
        if (!invalidate_old && !remember)
            return {Code::ok, true};
        Snapshots prepared;
        if (remember) {
            auto found = current_->sessions.find(query.session);
            if (found == current_->sessions.end() || found->second.retired())
                return {Code::retired};
            auto const* state = &found->second;
            if (state->turn > std::numeric_limits<Turn>::max() - state->retention)
                return {Code::overflow};
            prepared.emplace(query.file,
                             Snapshot{query.file, query.digest, lines, true, state->turn,
                                      state->turn + state->retention, SnapshotSource::mutation});
        }
        // Every allocation precedes mutation. Erase and insertion of the prepared
        // map node do not allocate; no partial read authority is published on OOM.
        if (!mutating())
            return {Code::stale};
        auto found = current_->sessions.find(query.session);
        if (found == current_->sessions.end())
            return {Code::ok, true};
        auto* state = &found->second;
        if (invalidate_old) {
            state->snapshots.erase(query.file);
            for (auto it = state->leases.begin(); it != state->leases.end();) {
                if (it->second.file_key == query.file)
                    state->leases.erase(it++);
                else
                    ++it;
            }
        }
        if (remember) {
            state->snapshots.erase(query.file);
            state->snapshots.insert(prepared.extract(prepared.begin()));
        }
        return {Code::ok, true};
    }
    [[nodiscard]] bool retired() const noexcept {
        return lifecycle_.state() == LifetimeMachine::State::Retired;
    }
    [[nodiscard]] Code close() noexcept {
        if (retired())
            return Code::ok;
        if (!discard() || !lifecycle_.dispatch<LifetimeMachine::Event::Retire>())
            return Code::stale;
        current_->sessions.clear();
        current_->contexts.clear();
        visible_.clear();
        return Code::ok;
    }
    [[nodiscard]] Receipt<Context> begin(Begin request) {
        if (request.session.empty() || request.input.empty() || !request.retention)
            return {Code::invalid};
        SessionSlot slot(&current_->sessions, request.session);
        auto facts = slot.row.borrow_ro()->plan_input(request.input);
        if (facts.code != Code::ok)
            return {facts.code};
        std::map<std::string, Turn, std::less<>> input;
        if (facts.fresh)
            input.emplace(request.input, facts.next);
        Context result{request.session, request.input, facts.next, request.retention};
        if (!mutating())
            return {Code::stale};
        slot.row->accept_input(request.retention, facts.next, transfer::move(input));
        slot.publish(&current_->sessions);
        return {Code::ok, transfer::move(result)};
    }
    [[nodiscard]] Receipt<Context> context(std::string id) {
        if (id.empty())
            return {Code::invalid};
        auto found = current_->sessions.find(id);
        if (found != current_->sessions.end())
            return {Code::ok, found->second.describe(transfer::move(id))};
        SessionSlot slot(&current_->sessions, id);
        auto result = slot.row.borrow_ro()->describe(transfer::move(id));
        if (!mutating())
            return {Code::stale};
        slot.publish(&current_->sessions);
        return {Code::ok, transfer::move(result)};
    }
    [[nodiscard]] Receipt<Context> begin_turn(BeginTurn request) {
        Contexts prepared;
        if (!request.turn_id.empty())
            prepared.emplace(request.turn_id, Context{request.input.session, request.input.input, 0,
                                                      request.input.retention});
        auto receipt = begin(std::exchange(request.input, {}));
        if (receipt.code != Code::ok)
            return receipt;
        if (!prepared.empty()) {
            prepared.begin()->second.turn = receipt.value.turn;
            current_->contexts.erase(request.turn_id);
            current_->contexts.insert(prepared.extract(prepared.begin()));
        }
        return receipt;
    }
    [[nodiscard]] Receipt<Context> context_for_turn(TurnQuery q) {
        auto const* id = &q.turn_id;
        if (id->empty() || !q.retention)
            return {Code::invalid};
        auto found = current_->contexts.find(*id);
        if (found != current_->contexts.end())
            return context(found->second.session);
        return begin_turn({*id, {"local:" + *id, *id, q.retention}});
    }
    [[nodiscard]] Status forget_turn(std::string id) {
        if (!mutating())
            return {Code::stale};
        current_->contexts.erase(id);
        return {Code::ok, true};
    }
    [[nodiscard]] Status set_visible(VisibleResults q) {
        std::sort(q.results.begin(), q.results.end());
        q.results.erase(std::unique(q.results.begin(), q.results.end()), q.results.end());
        std::map<std::string, std::vector<std::string>, std::less<>> prepared;
        prepared.emplace(q.turn_id, std::exchange(q.results, {}));
        if (!mutating())
            return {Code::stale};
        visible_.erase(q.turn_id);
        visible_.insert(prepared.extract(prepared.begin()));
        return {Code::ok, true};
    }
    [[nodiscard]] Receipt<std::optional<std::vector<std::string>>> visible(std::string id) const {
        auto found = visible_.find(id);
        return found == visible_.end()
                   ? Receipt<std::optional<std::vector<std::string>>>{Code::ok, {}}
                   : Receipt<std::optional<std::vector<std::string>>>{Code::ok, found->second};
    }
    [[nodiscard]] Status clear_visible(std::string id) {
        if (!mutating())
            return {Code::stale};
        visible_.erase(id);
        return {Code::ok, true};
    }
    [[nodiscard]] Receipt<Context> record(DeliveryRequest request) {
        if (request.session.empty())
            return {Code::invalid};
        SessionSlot slot(&current_->sessions, request.session);
        auto facts = slot.row.borrow_ro()->plan_receipt(transfer::move(request));
        if (facts.code != Code::ok)
            return {facts.code};
        auto plan = std::exchange(facts.plan, {});
        // Allocate both map nodes and the receipt before committing any effect.
        Leases leases;
        Snapshots snapshots;
        if (plan.lease) {
            auto key = plan.lease->result_id;
            leases.emplace(transfer::move(key), *std::exchange(plan.lease, std::nullopt));
        }
        if (plan.snapshot) {
            auto key = plan.snapshot->file_key;
            snapshots.emplace(transfer::move(key), *std::exchange(plan.snapshot, std::nullopt));
        }
        if (!mutating())
            return {Code::stale};
        slot.row->accept_receipt(transfer::move(leases), transfer::move(snapshots));
        slot.publish(&current_->sessions);
        return {Code::ok, transfer::move(facts).result};
    }
    [[nodiscard]] Receipt<std::optional<Grant>> file_grant(GrantQuery q) const {
        auto found = current_->sessions.find(q.file.session);
        if (found == current_->sessions.end() || found->second.retired())
            return {Code::ok, {}};
        return {Code::ok,
                grant(&found->second.leases, std::exchange(q.file.file, {}),
                      std::exchange(q.file.digest, {}), std::exchange(q.visible, std::nullopt))};
    }
    [[nodiscard]] Receipt<std::optional<Snapshot>> file_snapshot(FileQuery q) const {
        auto found = current_->sessions.find(q.session);
        if (found == current_->sessions.end() || found->second.retired())
            return {Code::ok, {}};
        auto const* s = &found->second;
        auto snapshot = s->snapshots.find(q.file);
        if (snapshot == s->snapshots.end() || s->turn >= snapshot->second.expires ||
            (!q.digest.empty() && snapshot->second.digest != q.digest))
            return {Code::ok, {}};
        return {Code::ok, snapshot->second};
    }
    [[nodiscard]] Status set_snapshot(SnapshotRequest q) {
        if (q.total_lines < 0)
            return {Code::invalid};
        SessionSlot slot(&current_->sessions, q.file.session);
        auto receipt = slot.row.borrow_ro()->plan_snapshot(transfer::move(q));
        if (receipt.code != Code::ok)
            return {receipt.code};
        Snapshots prepared;
        auto key = receipt.value.file_key;
        prepared.emplace(transfer::move(key), transfer::move(receipt).value);
        if (!mutating())
            return {Code::stale};
        slot.row->accept_receipt({}, transfer::move(prepared));
        slot.publish(&current_->sessions);
        return {Code::ok, true};
    }
    [[nodiscard]] Status invalidate(FileKey q) {
        return invalidate_file(q.session, q.file);
    }
    [[nodiscard]] Status invalidate_file(std::string session, std::string file) {
        auto found = current_->sessions.find(session);
        if (found == current_->sessions.end())
            return {Code::ok, true};
        if (!mutating())
            return {Code::stale};
        auto* s = &found->second;
        s->snapshots.erase(file);
        for (auto it = s->leases.begin(); it != s->leases.end();) {
            if (it->second.file_key == file)
                s->leases.erase(it++);
            else
                ++it;
        }
        return {Code::ok, true};
    }
    [[nodiscard]] Status retire_session(std::string id) {
        SessionSlot slot(&current_->sessions, id);
        if (!mutating())
            return {Code::stale};
        auto code = slot.row->retire() ? Code::ok : Code::stale;
        slot.publish(&current_->sessions);
        return {code, true};
    }
    [[nodiscard]] Receipt<std::vector<std::string>> retire_results(RetireResults request) {
        auto found = current_->sessions.find(request.session);
        if (found == current_->sessions.end())
            return {Code::ok, {}};
        auto* s = &found->second;
        std::vector<std::string> retired;
        for (auto id = request.results.cbegin(); id != request.results.cend(); ++id)
            if (s->leases.contains(*id))
                retired.push_back(*id);
        if (!retired.empty()) {
            if (!mutating())
                return {Code::stale};
            for (auto id = retired.cbegin(); id != retired.cend(); ++id)
                s->leases.erase(*id);
        }
        return {Code::ok, transfer::move(retired)};
    }
    [[nodiscard]] Receipt<StateData> snapshot() const {
        StateData result;
        result.reserve(current_->sessions.size());
        for (auto item = current_->sessions.cbegin(); item != current_->sessions.cend(); ++item) {
            auto const* row = &item->second;
            result.push_back({item->first, row->turn, row->retention, row->inputs, row->snapshots,
                              row->leases, row->retired()});
        }
        return {Code::ok, transfer::move(result)};
    }
    [[nodiscard]] Receipt<StateBundle> bundle() const {
        return {Code::ok, {snapshot().value, current_->contexts}};
    }
    [[nodiscard]] Receipt<CandidateNumber> prepare(StateBundle data) {
        SessionMap candidate;
        for (auto raw = data.sessions.begin(); raw != data.sessions.end(); ++raw) {
            if (raw->id.empty() || !raw->retention || candidate.contains(raw->id))
                return {Code::invalid};
            for (auto it = raw->inputs.cbegin(); it != raw->inputs.cend(); ++it)
                if (it->first.empty() || !it->second || it->second > raw->turn)
                    return {Code::invalid};
            for (auto it = raw->snapshots.cbegin(); it != raw->snapshots.cend(); ++it)
                if (it->first.empty() || it->first != it->second.file_key ||
                    it->second.total_lines < 0)
                    return {Code::invalid};
            for (auto it = raw->leases.cbegin(); it != raw->leases.cend(); ++it)
                if (it->first.empty() || it->first != it->second.result_id ||
                    it->second.file_key.empty() || it->second.digest.empty() ||
                    it->second.total_lines < 0)
                    return {Code::invalid};
            if (raw->retired &&
                (!raw->inputs.empty() || !raw->snapshots.empty() || !raw->leases.empty()))
                return {Code::invalid};
            auto retired = raw->retired;
            auto key = std::exchange(raw->id, {});
            auto* s =
                &candidate.try_emplace(transfer::move(key), std::exchange(*raw, {})).first->second;
            // Restore a historical retired lifetime without reviving its ownership.
            if (retired && !s->lifecycle.dispatch<LifetimeMachine::Event::Retire>())
                return {Code::stale};
            s->expire();
        }
        for (auto it = data.contexts.cbegin(); it != data.contexts.cend(); ++it) {
            auto found = candidate.find(it->second.session);
            if (it->first.empty() || it->second.session.empty() || it->second.input.empty() ||
                !it->second.retention || found == candidate.end() ||
                it->second.turn > found->second.turn)
                return {Code::invalid};
        }
        if (!next_)
            return {Code::overflow};
        if (!discard())
            return {Code::stale};
        auto id = CandidateNumber{next_++};
        prepared_.emplace(
            Prepared{{}, id, {transfer::move(candidate), transfer::move(data).contexts}});
        return {Code::ok, id};
    }
    [[nodiscard]] Status install(CandidateNumber id) noexcept {
        if (!prepared_ || prepared_->id != id)
            return {Code::stale};
        if (revision_ == std::numeric_limits<std::uint64_t>::max())
            return {Code::overflow};
        if (!prepared_->lifecycle.dispatch<RestoreMachine::Event::Publish>())
            return {Code::stale};
        current_.emplace((*std::exchange(prepared_, std::nullopt)).contents);
        visible_.clear();
        ++revision_;
        return {Code::ok, true};
    }
    [[nodiscard]] Status discard_prepared(CandidateNumber id) noexcept {
        if (!prepared_ || prepared_->id != id)
            return {Code::stale};
        return {discard() ? Code::ok : Code::stale, true};
    }
    [[nodiscard]] Status reset() noexcept {
        if (!mutating())
            return {Code::stale};
        current_->sessions.clear();
        current_->contexts.clear();
        visible_.clear();
        return {Code::ok, true};
    }
};
class StorePool {
    std::map<StoreNumber, std::unique_ptr<OwnerCell<Store>>> stores_;
    std::uint64_t next_ = 1;

  public:
    [[nodiscard]] Receipt<StoreNumber> create() {
        if (!next_)
            return {Code::overflow};
        auto id = StoreNumber{next_++};
        stores_.emplace(id, std::make_unique<OwnerCell<Store>>());
        return {Code::ok, id};
    }
    template <class R, class F> [[nodiscard]] R apply(StoreNumber id, F fn) {
        auto found = stores_.find(id);
        if (found == stores_.end())
            return {Code::missing};
        return found->second->apply(Store::Command<R, F>{transfer::move(fn)});
    }
    template <class R, class F> [[nodiscard]] R inspect(StoreNumber id, F fn) const {
        auto found = stores_.find(id);
        if (found == stores_.end())
            return {Code::missing};
        return found->second->query(Store::Command<R, F>{transfer::move(fn)});
    }
    [[nodiscard]] Status retire(StoreNumber id) noexcept {
        auto found = stores_.find(id);
        if (found == stores_.end())
            return id.value && (!next_ || id.value < next_) ? Status{Code::ok, true}
                                                            : Status{Code::missing};
        auto code = found->second->write(std::mem_fn(&Store::close));
        if (code == Code::ok)
            stores_.erase(found);
        return {code, code == Code::ok};
    }
    [[nodiscard]] Code close_all() noexcept {
        for (auto it = stores_.begin(); it != stores_.end(); ++it)
            if (auto code = it->second->write(std::mem_fn(&Store::close)); code != Code::ok)
                return code;
        stores_.clear();
        return Code::ok;
    }
};
}
