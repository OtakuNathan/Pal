#pragma once
#include "file_commit.hpp"
#include "logical_state.hpp"
#define SM_DEF "file_registry_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::execution::file_registry {
using logical::Code;
using logical::Delivery;
using logical::StoreNumber;
template <class T> using Receipt = logical::Receipt<T>;
using Strings = std::vector<std::string>;
using Visibility = std::optional<std::set<std::string, std::less<>>>;
enum class Error : std::uint64_t {
    none,
    closed,
    scope,
    capacity,
    sync,
    stale,
    conflict,
    closed_scope,
    result,
    retired,
    unknown,
    manifest,
    immutable,
    identity,
    complete,
    inherited,
    span,
    revision,
    already,
    action,
    busy,
    ticket,
    retired_operation,
    args
};
struct Phase final : jacquard::FileRegistryPhase::Machine<Phase> {
    struct Rules {
        template <State F, Event E, State T>
        constexpr bool operator()(trans_t<F, E, T>, Phase&) const noexcept {
            return true;
        }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
};
static_assert(Phase::validate_rulebook());
struct Live {
    std::string result, operation, identity;
    Delivery delivery;
};
struct Sync {
    std::string scope;
    std::uint64_t revision;
    std::string fingerprint;
    std::vector<Live> live;
    Strings pending;
    bool closed;
    Visibility visible;
};
struct Begin {
    std::string scope;
    std::uint64_t revision;
    std::string operation, action;
    bool args_valid = true;
};
struct Cancel {
    std::string scope, operation;
};
struct Admission {
    Error error = Error::none;
    std::uint64_t ticket = 0;
    StoreNumber store;
    Visibility visible;
};
struct Finish {
    std::string scope;
    std::uint64_t ticket;
    std::optional<Delivery> delivery;
};
struct Configure {
    std::uint64_t capacity;
};
// Fixed receipt slots are reserved before effects. The final callback stores
// POD facts without allocation, before any Portal/Python presentation work.
struct Effect {
    file_commit::Result physical;
    std::uint64_t failure = 0;
    Code owner_code = Code::ok;
    std::array<char, 64> digest{};
    logical::Line total = 0;
};
struct Retained {
    std::string operation;
    Effect value;
    bool ready = false;
};
// The same subset relation as the exported file engine: rendering offsets
// do not grant source text. Only the canonical line geometry is authority.
inline Error proof(Delivery const& original, Delivery const& delivered) noexcept {
    if (original.file_key != delivered.file_key || original.digest != delivered.digest ||
        original.total_lines != delivered.total_lines ||
        original.operation != delivered.operation ||
        original.before_digest != delivered.before_digest)
        return Error::identity;
    if ((delivered.empty_file && !original.empty_file) ||
        (delivered.complete_file && !original.complete_file))
        return Error::complete;
    if ((!delivered.inherited.empty() && original.inherited != delivered.inherited) ||
        (!delivered.parents.empty() && original.parents != delivered.parents))
        return Error::inherited;
    for (auto const& span : delivered.spans) {
        bool contained = false;
        for (auto const& source : original.spans) {
            if (span.start_line == source.start_line && span.end_line == source.end_line &&
                span.line_length == source.line_length &&
                source.visible_start <= span.visible_start &&
                span.visible_start <= span.visible_end && span.visible_end <= source.visible_end) {
                contained = true;
                break;
            }
        }
        if (!contained)
            return Error::span;
    }
    return Error::none;
}
// Only an FF lane may access this root and its scoped Lease cells. The pool
// is a synchronous scoped argument; neither its address nor a Store reference
// is retained across the external file handler's lifetime.
class Registry final {
    struct Scope {
        Phase phase;
        std::optional<std::uint64_t> revision;
        std::string fingerprint;
        StoreNumber store;
        std::map<std::string, Delivery, std::less<>> staged;
        std::set<std::string, std::less<>> retired_results, retired_operations;
        std::map<std::string, Live, std::less<>> live;
        Visibility visible;
        std::uint64_t ticket = 0;
        std::string operation;
        file_cancellation::Control control{};
        std::array<Retained, 64> effects{};
        std::size_t effect_slot = 64;
    };
    Phase lifetime_;
    std::map<std::string, std::unique_ptr<OwnerCell<Scope>>, std::less<>> scopes_;
    std::uint64_t capacity_ = 4096, next_ = 1;
    static void require(bool value) noexcept {
        if (!value)
            std::terminate();
    }
    Error ensure(logical::StorePool& pool, std::string const& name) {
        if (lifetime_.state() == Phase::State::Closed)
            return Error::closed;
        // Portal supplies UTF-8 Unicode. Count leading bytes as code points,
        // matching the existing 512-character scope boundary.
        if (name.empty() || std::count_if(name.begin(), name.end(), [](unsigned char byte) {
                                return (byte & 0xc0) != 0x80;
                            }) > 512)
            return Error::scope;
        if (scopes_.contains(name))
            return Error::none;
        if (scopes_.size() >= capacity_)
            return Error::capacity;
        auto store = pool.create();
        if (store.code != Code::ok)
            return Error::capacity;
        auto cell = std::make_unique<OwnerCell<Scope>>();
        cell->write([id = store.value](Scope& value) { value.store = id; });
        scopes_.emplace(name, std::move(cell));
        return Error::none;
    }

  public:
    [[nodiscard]] Receipt<Error> configure(std::uint64_t capacity) noexcept {
        if (lifetime_.state() == Phase::State::Closed)
            return {Code::ok, Error::closed};
        if (!scopes_.empty())
            return {Code::invalid};
        capacity_ = capacity;
        return {Code::ok, Error::none};
    }
    [[nodiscard]] Receipt<Error> sync(logical::StorePool& pool, Sync&& request) {
        if (auto error = ensure(pool, request.scope); error != Error::none)
            return {Code::ok, error};
        auto old =
            scopes_.find(request.scope)->second->read([](Scope const& value) { return value; });
        if (old.phase.state() == Phase::State::Running)
            return {Code::ok, Error::busy};
        if (old.revision && request.revision < *old.revision)
            return {Code::ok, Error::stale};
        if (old.revision && request.revision == *old.revision)
            return {Code::ok,
                    request.fingerprint == old.fingerprint ? Error::none : Error::conflict};
        if (old.phase.state() == Phase::State::Closed ||
            (request.closed && (!request.live.empty() || !request.pending.empty())))
            return {Code::ok, Error::closed_scope};
        for (auto const& value : request.pending)
            if (value.empty())
                return {Code::ok, Error::sync};
        auto candidate = pool.create();
        if (candidate.code != Code::ok)
            return {candidate.code};
        struct Candidate {
            logical::StorePool& pool;
            StoreNumber id;
            ~Candidate() {
                if (id.value)
                    (void)pool.retire(id);
            }
        } cleanup{pool, candidate.value};
        auto begun = pool.apply<Receipt<logical::Context>>(
            candidate.value, [&request](logical::Store& store) {
                return store.begin({request.scope, request.scope, 5});
            });
        if (begun.code != Code::ok)
            return {begun.code};
        std::map<std::string, Live, std::less<>> live;
        std::set<std::string, std::less<>> keep(request.pending.begin(), request.pending.end());
        for (auto& item : request.live) {
            if (item.result.empty() || item.operation.empty() || live.contains(item.result))
                return {Code::ok, Error::result};
            if (old.retired_results.contains(item.result) ||
                old.retired_operations.contains(item.operation))
                return {Code::ok, Error::retired};
            auto original = old.staged.find(item.operation);
            if (original == old.staged.end())
                return {Code::ok, Error::unknown};
            if (auto error = proof(original->second, item.delivery); error != Error::none)
                return {Code::ok, error};
            auto previous = old.live.find(item.result);
            if (previous != old.live.end() && previous->second.identity != item.identity)
                return {Code::ok, Error::immutable};
            item.delivery.result_id = item.result;
            auto recorded = pool.apply<Receipt<logical::Context>>(
                candidate.value, [&request, &item](logical::Store& store) {
                    return store.record({request.scope, item.delivery});
                });
            if (recorded.code != Code::ok)
                return {recorded.code};
            keep.insert(item.operation);
            auto identity = item.result;
            live.emplace(std::move(identity), std::move(item));
        }
        for (auto const& id : keep)
            if (old.retired_operations.contains(id))
                return {Code::ok, Error::retired_operation};
        for (auto const& [id, _] : old.live)
            if (!live.contains(id))
                old.retired_results.insert(id);
        for (auto it = old.staged.begin(); it != old.staged.end();) {
            if (!keep.contains(it->first)) {
                old.retired_operations.insert(it->first);
                it = old.staged.erase(it);
            } else
                ++it;
        }
        for (auto& retained : old.effects) {
            if (retained.ready && !keep.contains(retained.operation)) {
                old.retired_operations.insert(retained.operation);
                retained = {};
            }
        }
        const auto previous = old.store;
        old.store = candidate.value;
        old.live = std::move(live);
        old.visible = std::move(request.visible);
        old.revision = request.revision;
        old.fingerprint = std::move(request.fingerprint);
        if (request.closed)
            require(old.phase.dispatch<Phase::Event::Seal>());
        scopes_.find(request.scope)->second->write([value = std::move(old)](Scope& target) mutable {
            target = std::move(value);
        });
        cleanup.id = {};
        auto retired = pool.retire(previous);
        if (retired.code != Code::ok)
            return {retired.code};
        return {Code::ok, Error::none};
    }
    [[nodiscard]] Receipt<Admission> begin(logical::StorePool& pool, Begin&& request,
                                           file_cancellation::Control control = {}) {
        if (auto error = ensure(pool, request.scope); error != Error::none)
            return {Code::ok, {error}};
        return scopes_.find(request.scope)
            ->second->write([this, &request, control = std::move(control)](
                                Scope& scope) mutable -> Receipt<Admission> {
                if (scope.phase.state() == Phase::State::Running)
                    return {Code::ok, {Error::busy}};
                if (scope.phase.state() != Phase::State::Ready || !scope.revision ||
                    *scope.revision != request.revision)
                    return {Code::ok, {Error::revision}};
                if (!request.args_valid)
                    return {Code::ok, {Error::args}};
                if (scope.retired_operations.contains(request.operation) ||
                    scope.staged.contains(request.operation))
                    return {Code::ok, {Error::already}};
                if (request.action != "read" && request.action != "edit" &&
                    request.action != "write")
                    return {Code::ok, {Error::action}};
                if (request.operation.empty())
                    return {Code::ok, {Error::result}};
                if (!next_)
                    return {Code::overflow};
                std::size_t slot = scope.effects.size();
                for (std::size_t i = 0; i < scope.effects.size(); ++i) {
                    if (scope.effects[i].ready && scope.effects[i].operation == request.operation)
                        return {Code::ok, {Error::already}};
                    if (request.action != "read" && !scope.effects[i].ready)
                        slot = i;
                }
                if (request.action != "read" && slot == scope.effects.size())
                    return {Code::ok, {Error::capacity}};
                Admission result{Error::none, next_, scope.store, scope.visible};
                scope.operation = std::move(request.operation);
                scope.control = std::move(control);
                scope.effect_slot = slot;
                scope.ticket = next_++;
                require(scope.phase.dispatch<Phase::Event::Start>());
                return {Code::ok, std::move(result)};
            });
    }
    [[nodiscard]] logical::Status cancel(Cancel const& request) noexcept {
        auto found = scopes_.find(request.scope);
        if (found == scopes_.end())
            return {Code::ok, false};
        return found->second->read([&](Scope const& scope) -> logical::Status {
            if (scope.phase.state() != Phase::State::Running ||
                scope.operation != request.operation || !scope.control ||
                file_cancellation::kind(&scope.control) != file_cancellation::Kind::none)
                return {Code::ok, false};
            scope.control->cancel();
            return {Code::ok, true};
        });
    }
    [[nodiscard]] bool retain_effect(StoreNumber store, Effect value) noexcept {
        for (auto const& [_, cell] : scopes_) {
            bool matched = cell->write([&](Scope& scope) noexcept {
                if (scope.store != store || scope.phase.state() != Phase::State::Running ||
                    scope.effect_slot >= scope.effects.size())
                    return false;
                auto& retained = scope.effects[scope.effect_slot];
                retained.value = value;
                retained.ready = true;
                return true;
            });
            if (matched)
                return true;
        }
        return false; // Local tools have no registry operation identity.
    }
    [[nodiscard]] Receipt<std::optional<Effect>> effect(Cancel const& query) const noexcept {
        auto found = scopes_.find(query.scope);
        if (found == scopes_.end())
            return {Code::ok, {}};
        return found->second->read([&](Scope const& scope) -> Receipt<std::optional<Effect>> {
            if (scope.phase.state() == Phase::State::Running &&
                scope.operation == query.operation && scope.effect_slot < scope.effects.size()) {
                auto const& active = scope.effects[scope.effect_slot];
                return {Code::ok,
                        active.ready ? std::optional<Effect>{active.value} : std::nullopt};
            }
            for (auto const& retained : scope.effects)
                if (retained.ready && retained.operation == query.operation)
                    return {Code::ok, retained.value};
            return {Code::ok, {}};
        });
    }
    [[nodiscard]] Receipt<Error> finish(Finish request) {
        return finish_inplace(request.scope, request.ticket, std::move(request.delivery));
    }
    [[nodiscard]] Receipt<Error> finish_inplace(std::string const& name, std::uint64_t ticket,
                                                std::optional<Delivery> delivery) {
        auto found = scopes_.find(name);
        if (found == scopes_.end())
            return {Code::ok, Error::ticket};
        return found->second->write([&](Scope& scope) -> Receipt<Error> {
            if (scope.phase.state() != Phase::State::Running || !ticket || ticket != scope.ticket)
                return {Code::ok, Error::ticket};
            if (delivery)
                scope.staged.emplace(scope.operation, std::move(*delivery));
            if (scope.effect_slot < scope.effects.size() && scope.effects[scope.effect_slot].ready)
                scope.effects[scope.effect_slot].operation = std::move(scope.operation);
            else
                scope.operation.clear();
            scope.effect_slot = scope.effects.size();
            scope.control = {};
            scope.ticket = 0;
            require(scope.phase.dispatch<Phase::Event::Finish>());
            return {Code::ok, Error::none};
        });
    }
    [[nodiscard]] Receipt<Error> close(logical::StorePool& pool) {
        for (auto const& [_, cell] : scopes_)
            if (cell->read([](Scope const& scope) {
                    return scope.phase.state() == Phase::State::Running;
                }))
                return {Code::ok, Error::busy};
        if (lifetime_.state() == Phase::State::Ready)
            require(lifetime_.dispatch<Phase::Event::Seal>());
        for (auto const& [_, cell] : scopes_) {
            const auto id = cell->read([](Scope const& scope) { return scope.store; });
            if (auto result = pool.retire(id); result.code != Code::ok)
                return {result.code};
        }
        scopes_.clear();
        return {Code::ok, Error::none};
    }
};
}
