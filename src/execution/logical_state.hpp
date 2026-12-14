#pragma once
#include "logical_delivery.hpp"
#include "owner_cell.hpp"
#include <memory>
#define SM_DEF "logical_lifetime_phase.inc"
#include "jacquard/machine.hpp"
#define SM_DEF "logical_restore_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::execution::logical {
struct LifetimeMachine final : jacquard::LogicalLifetimePhase::Machine<LifetimeMachine> {
    struct Rules {
        template <State F, Event E, State T>
        constexpr bool operator()(trans_t<F, E, T>, LifetimeMachine&) const noexcept {
            return true;
        }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
};
struct RestoreMachine final : jacquard::LogicalRestorePhase::Machine<RestoreMachine> {
    struct Rules {
        template <State F, Event E, State T>
        constexpr bool operator()(trans_t<F, E, T>, RestoreMachine&) const noexcept {
            return true;
        }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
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
    auto operator<=>(StoreNumber const&) const = default;
};
struct CandidateNumber {
    std::uint64_t value = 0;
    auto operator<=>(CandidateNumber const&) const = default;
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
    void expire() {
        for (auto it = snapshots.begin(); it != snapshots.end();) {
            if (turn >= it->second.expires)
                it = snapshots.erase(it);
            else
                ++it;
        }
    }
};
using SessionMap = std::map<std::string, Session, std::less<>>;
class Store {
    LifetimeMachine lifecycle_;
    std::uint64_t revision_ = 0;
    SessionMap sessions_;
    Contexts turn_contexts_;
    std::map<std::string, std::vector<std::string>, std::less<>> visible_;
    struct Prepared {
        RestoreMachine lifecycle;
        CandidateNumber id;
        SessionMap sessions;
        Contexts contexts;
    };
    std::optional<Prepared> prepared_;
    std::uint64_t next_ = 1;
    // Prepare a missing map node before mutating published state. The
    // transaction owns the write authority; no iterator or session reference
    // escapes a Lease callback.
    struct SessionSlot {
        lease::access::exclusive_access<SessionMap> owner;
        std::string_view id;
        SessionMap prepared;
        SessionSlot(lease::access::exclusive_access<SessionMap> sessions, std::string_view identity)
            : owner(std::move(sessions)), id(identity) {
            if (!owner.borrow_ro().read(
                    [identity](auto const& values) { return values.contains(identity); }))
                prepared.try_emplace(std::string(identity));
        }
        template <class F> auto read(F fn) const {
            using R = std::invoke_result_t<F, Session const&>;
            static_assert(!std::is_reference_v<R> && !std::is_pointer_v<R> &&
                          !std::ranges::borrowed_range<R>);
            return owner.borrow_ro().read(
                [this, fn = std::move(fn)](SessionMap const& values) mutable {
                    auto found = values.find(id);
                    return fn(found == values.end() ? std::as_const(prepared.begin()->second)
                                                    : found->second);
                });
        }
        template <class F> auto commit(F fn) {
            using R = std::invoke_result_t<F, Session&>;
            static_assert(!std::is_reference_v<R> && !std::is_pointer_v<R> &&
                          !std::ranges::borrowed_range<R>);
            return owner.write([this, fn = std::move(fn)](SessionMap& values) mutable {
                auto prior = values.find(id);
                if (prior == values.end())
                    prior = values.insert(prepared.extract(prepared.begin())).position;
                return fn(prior->second);
            });
        }
    };
    static Context describe(std::string const& id, std::string const& input, Session const& s) {
        return {id, input, s.turn, s.retention};
    }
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
    [[nodiscard]] bool file_session_live(std::string const& session) const noexcept {
        auto found = sessions_.find(session);
        return found != sessions_.end() && !found->second.retired();
    }
    [[nodiscard]] Status publish_read(std::uint64_t expected, FileQuery const& query, Line lines,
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
            auto found = sessions_.find(query.session);
            if (found == sessions_.end() || found->second.retired())
                return {Code::retired};
            auto const& state = found->second;
            if (state.turn > std::numeric_limits<Turn>::max() - state.retention)
                return {Code::overflow};
            prepared.emplace(query.file,
                             Snapshot{query.file, query.digest, lines, true, state.turn,
                                      state.turn + state.retention, SnapshotSource::mutation});
        }
        // Every allocation precedes mutation. Erase and insertion of the prepared
        // map node do not allocate; no partial read authority is published on OOM.
        if (!mutating())
            return {Code::stale};
        auto found = sessions_.find(query.session);
        if (found == sessions_.end())
            return {Code::ok, true};
        auto& state = found->second;
        if (invalidate_old) {
            state.snapshots.erase(query.file);
            for (auto it = state.leases.begin(); it != state.leases.end();) {
                if (it->second.file_key == query.file)
                    it = state.leases.erase(it);
                else
                    ++it;
            }
        }
        if (remember) {
            state.snapshots.erase(query.file);
            state.snapshots.insert(prepared.extract(prepared.begin()));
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
        sessions_.clear();
        turn_contexts_.clear();
        visible_.clear();
        return Code::ok;
    }
    [[nodiscard]] Receipt<Context> begin(Begin const& request) {
        if (request.session.empty() || request.input.empty() || !request.retention)
            return {Code::invalid};
        SessionSlot slot(lease::access::make_rw(sessions_), request.session);
        struct Facts {
            Code code;
            bool fresh;
            Turn next;
        };
        auto facts =
            slot.read([key = std::string_view(request.input)](Session const& old) -> Facts {
                if (old.retired())
                    return {Code::retired, false, 0};
                bool fresh = !old.inputs.contains(key);
                if (fresh && old.turn == std::numeric_limits<Turn>::max())
                    return {Code::overflow, false, 0};
                return {Code::ok, fresh, old.turn + static_cast<Turn>(fresh)};
            });
        if (facts.code != Code::ok)
            return {facts.code};
        std::map<std::string, Turn, std::less<>> input;
        if (facts.fresh)
            input.emplace(request.input, facts.next);
        Context result{request.session, request.input, facts.next, request.retention};
        if (!mutating())
            return {Code::stale};
        slot.commit([facts, retention = request.retention,
                     input = std::move(input)](Session& state) mutable {
            state.retention = retention;
            if (facts.fresh) {
                state.inputs.insert(input.extract(input.begin()));
                state.turn = facts.next;
            }
            state.expire();
        });
        return {Code::ok, std::move(result)};
    }
    [[nodiscard]] Receipt<Context> context(std::string const& id) {
        if (id.empty())
            return {Code::invalid};
        auto found = sessions_.find(id);
        if (found != sessions_.end())
            return {Code::ok, describe(id, "", found->second)};
        SessionSlot slot(lease::access::make_rw(sessions_), id);
        auto result =
            slot.read([key = id](Session const& state) { return describe(key, "", state); });
        if (!mutating())
            return {Code::stale};
        slot.commit([](Session&) {});
        return {Code::ok, std::move(result)};
    }
    [[nodiscard]] Receipt<Context> begin_turn(BeginTurn const& request) {
        Contexts prepared;
        if (!request.turn_id.empty())
            prepared.emplace(request.turn_id, Context{request.input.session, request.input.input, 0,
                                                      request.input.retention});
        auto receipt = begin(request.input);
        if (receipt.code != Code::ok)
            return receipt;
        if (!prepared.empty()) {
            prepared.begin()->second.turn = receipt.value.turn;
            turn_contexts_.erase(request.turn_id);
            turn_contexts_.insert(prepared.extract(prepared.begin()));
        }
        return receipt;
    }
    [[nodiscard]] Receipt<Context> context_for_turn(TurnQuery const& q) {
        auto const& id = q.turn_id;
        if (id.empty() || !q.retention)
            return {Code::invalid};
        auto found = turn_contexts_.find(id);
        if (found != turn_contexts_.end())
            return context(found->second.session);
        return begin_turn({id, {"local:" + id, id, q.retention}});
    }
    [[nodiscard]] Status forget_turn(std::string const& id) {
        if (!mutating())
            return {Code::stale};
        turn_contexts_.erase(id);
        return {Code::ok, true};
    }
    [[nodiscard]] Status set_visible(VisibleResults q) {
        std::sort(q.results.begin(), q.results.end());
        q.results.erase(std::unique(q.results.begin(), q.results.end()), q.results.end());
        std::map<std::string, std::vector<std::string>, std::less<>> prepared;
        prepared.emplace(q.turn_id, std::move(q.results));
        if (!mutating())
            return {Code::stale};
        visible_.erase(q.turn_id);
        visible_.insert(prepared.extract(prepared.begin()));
        return {Code::ok, true};
    }
    [[nodiscard]] Receipt<std::optional<std::vector<std::string>>>
    visible(std::string const& id) const {
        auto found = visible_.find(id);
        return found == visible_.end()
                   ? Receipt<std::optional<std::vector<std::string>>>{Code::ok, {}}
                   : Receipt<std::optional<std::vector<std::string>>>{Code::ok, found->second};
    }
    [[nodiscard]] Status clear_visible(std::string const& id) {
        if (!mutating())
            return {Code::stale};
        visible_.erase(id);
        return {Code::ok, true};
    }
    [[nodiscard]] Receipt<Context> record(DeliveryRequest const& request) {
        if (request.session.empty())
            return {Code::invalid};
        SessionSlot slot(lease::access::make_rw(sessions_), request.session);
        struct Facts {
            Code code;
            DeliveryPlan plan;
            Context result;
        };
        auto facts = slot.read([&request](Session const& old) -> Facts {
            if (old.retired())
                return {Code::retired, {}, {}};
            DeliveryPlan plan{DeliveryCode::ok, {}, {}};
            if (request.delivery)
                plan = prepare_delivery(*request.delivery, old.leases, old.snapshots, old.turn,
                                        old.retention);
            if (plan.code != DeliveryCode::ok)
                return {
                    plan.code == DeliveryCode::overflow ? Code::overflow : Code::invalid, {}, {}};
            return {Code::ok, std::move(plan), describe(request.session, "", old)};
        });
        if (facts.code != Code::ok)
            return {facts.code};
        auto plan = std::move(facts.plan);
        // Allocate both map nodes and the receipt before committing any effect.
        Leases leases;
        Snapshots snapshots;
        if (plan.lease) {
            auto key = plan.lease->result_id;
            leases.emplace(std::move(key), std::move(*plan.lease));
        }
        if (plan.snapshot) {
            auto key = plan.snapshot->file_key;
            snapshots.emplace(std::move(key), std::move(*plan.snapshot));
        }
        if (!mutating())
            return {Code::stale};
        slot.commit(
            [leases = std::move(leases), snapshots = std::move(snapshots)](Session& state) mutable {
                if (!leases.empty()) {
                    state.leases.erase(leases.begin()->first);
                    state.leases.insert(leases.extract(leases.begin()));
                }
                if (!snapshots.empty()) {
                    state.snapshots.erase(snapshots.begin()->first);
                    state.snapshots.insert(snapshots.extract(snapshots.begin()));
                }
            });
        return {Code::ok, std::move(facts.result)};
    }
    [[nodiscard]] Receipt<std::optional<Grant>> file_grant(GrantQuery const& q) const {
        auto found = sessions_.find(q.file.session);
        if (found == sessions_.end() || found->second.retired())
            return {Code::ok, {}};
        return {Code::ok, grant(found->second.leases, q.file.file, q.file.digest, q.visible)};
    }
    [[nodiscard]] Receipt<std::optional<Snapshot>> file_snapshot(FileQuery const& q) const {
        auto found = sessions_.find(q.session);
        if (found == sessions_.end() || found->second.retired())
            return {Code::ok, {}};
        auto const& s = found->second;
        auto snapshot = s.snapshots.find(q.file);
        if (snapshot == s.snapshots.end() || s.turn >= snapshot->second.expires ||
            (!q.digest.empty() && snapshot->second.digest != q.digest))
            return {Code::ok, {}};
        return {Code::ok, snapshot->second};
    }
    [[nodiscard]] Status set_snapshot(SnapshotRequest const& q) {
        if (q.total_lines < 0)
            return {Code::invalid};
        SessionSlot slot(lease::access::make_rw(sessions_), q.file.session);
        auto receipt = slot.read([&q](Session const& old) -> Receipt<Snapshot> {
            if (old.retired())
                return {Code::retired};
            if (old.turn > std::numeric_limits<Turn>::max() - old.retention)
                return {Code::overflow};
            return {Code::ok, Snapshot{q.file.file, q.file.digest, q.total_lines, q.complete,
                                       old.turn, old.turn + old.retention, q.source}};
        });
        if (receipt.code != Code::ok)
            return {receipt.code};
        Snapshots prepared;
        prepared.emplace(q.file.file, std::move(receipt.value));
        if (!mutating())
            return {Code::stale};
        slot.commit([prepared = std::move(prepared)](Session& state) mutable {
            state.snapshots.erase(prepared.begin()->first);
            state.snapshots.insert(prepared.extract(prepared.begin()));
        });
        return {Code::ok, true};
    }
    [[nodiscard]] Status invalidate(FileKey const& q) {
        return invalidate_file(q.session, q.file);
    }
    // Synchronous non-escaping views into the owning mutation request.
    [[nodiscard]] Status invalidate_file(std::string const& session, std::string const& file) {
        auto found = sessions_.find(session);
        if (found == sessions_.end())
            return {Code::ok, true};
        if (!mutating())
            return {Code::stale};
        auto& s = found->second;
        s.snapshots.erase(file);
        for (auto it = s.leases.begin(); it != s.leases.end();) {
            if (it->second.file_key == file)
                it = s.leases.erase(it);
            else
                ++it;
        }
        return {Code::ok, true};
    }
    [[nodiscard]] Status retire_session(std::string const& id) {
        SessionSlot slot(lease::access::make_rw(sessions_), id);
        if (!mutating())
            return {Code::stale};
        return slot.commit([](Session& state) -> Status {
            return {state.retire() ? Code::ok : Code::stale, true};
        });
    }
    [[nodiscard]] Receipt<std::vector<std::string>> retire_results(RetireResults const& request) {
        auto found = sessions_.find(request.session);
        if (found == sessions_.end())
            return {Code::ok, {}};
        auto& s = found->second;
        std::vector<std::string> retired;
        for (auto const& id : request.results)
            if (s.leases.contains(id))
                retired.push_back(id);
        if (!retired.empty()) {
            if (!mutating())
                return {Code::stale};
            for (auto const& id : retired)
                s.leases.erase(id);
        }
        return {Code::ok, std::move(retired)};
    }
    [[nodiscard]] Receipt<StateData> snapshot() const {
        StateData result;
        result.reserve(sessions_.size());
        for (auto const& [id, s] : sessions_)
            result.push_back(
                {id, s.turn, s.retention, s.inputs, s.snapshots, s.leases, s.retired()});
        return {Code::ok, std::move(result)};
    }
    [[nodiscard]] Receipt<StateBundle> bundle() const {
        return {Code::ok, {snapshot().value, turn_contexts_}};
    }
    [[nodiscard]] Receipt<CandidateNumber> prepare(StateBundle data) {
        SessionMap candidate;
        for (auto& raw : data.sessions) {
            if (raw.id.empty() || !raw.retention || candidate.contains(raw.id))
                return {Code::invalid};
            for (auto const& [id, turn] : raw.inputs)
                if (id.empty() || !turn || turn > raw.turn)
                    return {Code::invalid};
            for (auto const& [id, snapshot] : raw.snapshots)
                if (id.empty() || id != snapshot.file_key || snapshot.total_lines < 0)
                    return {Code::invalid};
            for (auto const& [id, lease] : raw.leases)
                if (id.empty() || id != lease.result_id || lease.file_key.empty() ||
                    lease.digest.empty() || lease.total_lines < 0)
                    return {Code::invalid};
            if (raw.retired &&
                (!raw.inputs.empty() || !raw.snapshots.empty() || !raw.leases.empty()))
                return {Code::invalid};
            auto& s = candidate[raw.id];
            // Restore a historical retired lifetime without reviving its ownership.
            if (raw.retired && !s.lifecycle.dispatch<LifetimeMachine::Event::Retire>())
                return {Code::stale};
            s.turn = raw.turn;
            s.retention = raw.retention;
            s.inputs = std::move(raw.inputs);
            s.snapshots = std::move(raw.snapshots);
            s.leases = std::move(raw.leases);
            s.expire();
        }
        for (auto const& [turn, context] : data.contexts) {
            auto found = candidate.find(context.session);
            if (turn.empty() || context.session.empty() || context.input.empty() ||
                !context.retention || found == candidate.end() || context.turn > found->second.turn)
                return {Code::invalid};
        }
        if (!next_)
            return {Code::overflow};
        if (!discard())
            return {Code::stale};
        auto id = CandidateNumber{next_++};
        prepared_.emplace(Prepared{{}, id, std::move(candidate), std::move(data.contexts)});
        return {Code::ok, id};
    }
    [[nodiscard]] Status install(CandidateNumber id) noexcept {
        if (!prepared_ || prepared_->id != id)
            return {Code::stale};
        if (revision_ == std::numeric_limits<std::uint64_t>::max())
            return {Code::overflow};
        if (!prepared_->lifecycle.dispatch<RestoreMachine::Event::Publish>())
            return {Code::stale};
        sessions_.swap(prepared_->sessions);
        turn_contexts_.swap(prepared_->contexts);
        visible_.clear();
        prepared_.reset();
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
        sessions_.clear();
        turn_contexts_.clear();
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
        return found->second->write([fn = std::move(fn)](Store& store) mutable -> R {
            if (store.retired())
                return {Code::missing};
            return fn(store);
        });
    }
    template <class R, class F> [[nodiscard]] R inspect(StoreNumber id, F fn) const {
        auto found = stores_.find(id);
        if (found == stores_.end())
            return {Code::missing};
        return found->second->read([fn = std::move(fn)](Store const& store) mutable -> R {
            if (store.retired())
                return {Code::missing};
            return fn(store);
        });
    }
    [[nodiscard]] Status retire(StoreNumber id) noexcept {
        auto found = stores_.find(id);
        if (found == stores_.end())
            return id.value && (!next_ || id.value < next_) ? Status{Code::ok, true}
                                                            : Status{Code::missing};
        auto code = found->second->write([](Store& store) { return store.close(); });
        if (code == Code::ok)
            stores_.erase(found);
        return {code, code == Code::ok};
    }
    [[nodiscard]] Code close_all() noexcept {
        for (auto& [_, store] : stores_)
            if (auto code = store->write([](Store& value) { return value.close(); });
                code != Code::ok)
                return code;
        stores_.clear();
        return Code::ok;
    }
};
}
