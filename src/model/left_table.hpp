#pragma once
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "pal_native/model_host_values.hpp"
#include "pal_native/prompt_ir.hpp"
#include <map>
#include "pal_native/drain.hpp"
#include <set>
#define SM_DEF "left_phase.inc"
#include "jacquard/machine.hpp"
namespace pal::native_v1::model {
struct LeftMachine final : jacquard::ModelLeftPhase::Machine<LeftMachine> {

    using Hooks = jacquard::overload<jacquard::no_hook, jacquard::allow_all>;
};
static_assert(LeftMachine::validate_rulebook());
class LeftTable {
    using Ids = std::set<std::string, std::less<>>;
    struct Recipe {
        std::string preamble;
        ir::MessageBatch preamble_batch;
        ir::StableBatchList batches;
    };
    struct Publication {
        std::uint64_t token, generation, revision;
        ir::FrozenLeftRef value;
        std::size_t count;
    };
    struct Entry {
        LeftMachine phase;
        std::uint64_t identity = 0;
        Ids ids;
        std::optional<Recipe> recipe;
        std::optional<Publication> published;
        void publish(Publication next, Ids added, std::optional<Recipe> source, bool append) {
            if (append) {
                if (!phase.dispatch<LeftMachine::Event::Append>())
                    broken();
            } else {
                if (!phase.dispatch<LeftMachine::Event::Replace>())
                    broken();
                ids.clear();
            }
            ids.merge(added);
            if (!added.empty())
                broken();
            if (source)
                recipe.emplace(*transfer::move(source));
            else
                recipe.reset();
            published.emplace(transfer::move(next));
        }
    };
    using Values = std::map<LeftKey, Entry, std::less<>>;
    Values values_;
    std::uint64_t next_ = 1;
    std::size_t limit_;
    static ir::Result<ir::MessageBatch> decode_preamble(std::string_view text) {
        auto parsed = ir::parse_json(text);
        if (std::holds_alternative<ir::Error>(parsed))
            return std::get<ir::Error>(transfer::move(parsed));
        return ir::decode_messages(std::get<ir::Json>(transfer::move(parsed)));
    }
    static bool valid(LeftKey const* key) noexcept {
        return !key->endpoint.empty() && !key->scope.empty() && key->endpoint.size() <= 512 &&
               key->scope.size() <= 512;
    }
    static LeftReceipt error(ir::Error value) noexcept {
        auto code = value.kind == ir::ErrorKind::limit    ? LeftCode::limit
                    : value.kind == ir::ErrorKind::syntax ? LeftCode::syntax
                                                          : LeftCode::schema;
        return {code, value.diagnostic};
    }
    [[noreturn]] static void broken() noexcept {
        std::fputs("native model left publication invariant\n", stderr);
        std::terminate();
    }
    static void forget(Entry* entry) noexcept {
        if (!entry->phase.dispatch<LeftMachine::Event::Forget>())
            broken();
    }

    LeftReceipt publish(Values::iterator found, LeftKey key, bool append, std::uint64_t identity,
                        std::uint64_t generation, std::uint64_t revision, ir::FrozenLeftRef value,
                        std::size_t count, Ids added, std::optional<Recipe> recipe) {
        const auto token = next_;
        // All payload validation and allocation for semantic values happened
        // before changing the owner index. The exact base was checked above.
        Publication next{token, generation, revision, transfer::move(value), count};
        if (found == values_.end()) {
            Values detached;
            auto [where, inserted] = detached.try_emplace(transfer::move(key));
            if (!inserted)
                broken();
            where->second.identity = identity;
            where->second.publish(transfer::move(next), transfer::move(added),
                                  transfer::move(recipe), false);
            values_.merge(detached);
            if (!detached.empty())
                broken();
        } else
            found->second.publish(transfer::move(next), transfer::move(added),
                                  transfer::move(recipe), append);
        ++next_;
        return {LeftCode::ok, {}, token, count};
    }

  public:
    explicit LeftTable(std::size_t limit) : limit_(limit) {}
    LeftReceipt update(LeftAccess base, LeftChange change, ir::MessageBatch segment) {
        if (!valid(&base.key) || !segment || segment->empty())
            return {LeftCode::invalid, "invalid native left update"};
        auto found = values_.find(base.key);
        const bool present = found != values_.end();
        if ((present ? found->second.published->token : 0) != base.token ||
            (!present && change == LeftChange::append))
            return {LeftCode::stale, "native left base changed"};
        if (!present && values_.size() >= limit_)
            return {LeftCode::capacity, "native left scope capacity"};
        if (!next_)
            return {LeftCode::exhausted, "native left token exhausted"};
        const bool append = change == LeftChange::append;
        Ids added;
        for (auto message : ir::MessageRange(segment)) {
            if (message.prompt_region != ir::Region::stable_system &&
                message.prompt_region != ir::Region::settled_history)
                return {LeftCode::schema, "active message cannot enter frozen left"};
            if (!added.emplace(message.message_id).second ||
                (append && found->second.ids.contains(message.message_id)))
                return {LeftCode::schema, "duplicate frozen left message identity"};
        }
        const auto generation = present ? found->second.published->generation : 0;
        if (!append && generation == std::numeric_limits<std::uint64_t>::max())
            return {LeftCode::exhausted, "native left generation exhausted"};
        const auto next_generation = append ? generation : generation + 1;
        const auto identity = present ? found->second.identity : next_;
        const auto token = next_;
        if (append &&
            found->second.published->revision == std::numeric_limits<std::uint64_t>::max())
            return {LeftCode::exhausted, "native left revision exhausted"};
        const auto revision = append ? found->second.published->revision + 1 : 1;
        ir::LeftStamp stamp{"model-left-" + std::to_string(identity),
                            "cut-" + std::to_string(token), revision, next_generation};
        auto sealed = ir::NativeValues::seal_left(transfer::move(stamp), transfer::move(segment),
                                                  append ? found->second.published->value
                                                         : ir::FrozenLeftRef{});
        if (std::holds_alternative<ir::Error>(sealed))
            return error(std::get<ir::Error>(transfer::move(sealed)));
        auto value = std::get<ir::FrozenLeftRef>(transfer::move(sealed));
        auto count = value->message_count();
        return publish(found, transfer::move(base).key, append, identity, next_generation, revision,
                       transfer::move(value), count, transfer::move(added), {});
    }
    LeftReceipt synchronize(LeftSync input) {
        auto base = std::exchange(input.base, {});
        if (!valid(&base.key))
            return {LeftCode::invalid, "invalid native left scope"};
        auto found = values_.find(base.key);
        const bool present = found != values_.end();
        if ((present ? found->second.published->token : 0) != base.token)
            return {LeftCode::stale, "native left base changed"};
        if (!present && values_.size() >= limit_)
            return {LeftCode::capacity, "native left scope capacity"};
        if (!input.batches.valid())
            return {LeftCode::invalid, "missing native history batch"};
        auto* old = present && found->second.recipe ? &*found->second.recipe : nullptr;
        const bool same_preamble = old && old->preamble == input.preamble;
        const bool prefix = same_preamble && old->batches.prefix_of(&input.batches);
        if (prefix && input.batches.size() == old->batches.size())
            return {
                LeftCode::ok, {}, found->second.published->token, found->second.published->count};
        auto prepared = same_preamble ? ir::Result<ir::MessageBatch>{old->preamble_batch}
                                      : decode_preamble(input.preamble);
        if (std::holds_alternative<ir::Error>(prepared))
            return error(std::get<ir::Error>(transfer::move(prepared)));
        auto preamble = std::get<ir::MessageBatch>(transfer::move(prepared));
        const bool append = prefix;
        Recipe recipe{std::exchange(input.preamble, {}), preamble,
                      std::exchange(input.batches, {})};
        std::vector<ir::MessageBatch> segments;
        if (!append && !preamble->empty())
            segments.push_back(preamble);
        auto start = append ? old->batches.size() : 0;
        for (auto i = start; i < recipe.batches.size(); ++i)
            if (!recipe.batches[i]->empty())
                segments.push_back(recipe.batches[i]);
        if (segments.empty()) {
            if (!append)
                return {LeftCode::invalid, "empty native left recipe"};
            // Adding an invisible/empty source changes the recipe, not L.
            found->second.recipe.emplace(transfer::move(recipe));
            return {
                LeftCode::ok, {}, found->second.published->token, found->second.published->count};
        }
        if (!next_)
            return {LeftCode::exhausted, "native left token exhausted"};
        const auto generation = present ? found->second.published->generation : 0;
        if (!append && generation == std::numeric_limits<std::uint64_t>::max())
            return {LeftCode::exhausted, "native left generation exhausted"};
        const auto next_generation = append ? generation : generation + 1;
        const auto identity = present ? found->second.identity : next_;
        auto revision = append ? found->second.published->revision : 0;
        if (segments.size() > std::numeric_limits<std::uint64_t>::max() - revision)
            return {LeftCode::exhausted, "native left revision exhausted"};
        Ids added;
        std::optional<ir::FrozenLeftRef> parent;
        if (append)
            parent.emplace(found->second.published->value);
        // Stable source objects are owning immutable native batches. Only
        // previously unseen fragments are validated and sealed into the chain.
        for (auto segment : transfer::Drain{transfer::move(segments)}) {
            for (auto message : ir::MessageRange(segment)) {
                if (message.prompt_region != ir::Region::stable_system &&
                    message.prompt_region != ir::Region::settled_history)
                    return {LeftCode::schema, "active message cannot enter frozen left"};
                if (!added.emplace(message.message_id).second ||
                    (append && found->second.ids.contains(message.message_id)))
                    return {LeftCode::schema, "duplicate frozen left message identity"};
            }
            ++revision;
            ir::LeftStamp stamp{"model-left-" + std::to_string(identity),
                                "cut-" + std::to_string(next_) + "-" + std::to_string(revision),
                                revision, next_generation};
            auto sealed = ir::NativeValues::seal_left(
                transfer::move(stamp), transfer::move(segment),
                std::exchange(parent, std::nullopt).value_or(ir::FrozenLeftRef{}));
            if (std::holds_alternative<ir::Error>(sealed))
                return error(std::get<ir::Error>(transfer::move(sealed)));
            parent.emplace(std::get<ir::FrozenLeftRef>(transfer::move(sealed)));
        }
        auto value = *transfer::move(parent);
        auto count = value->message_count();
        return publish(found, transfer::move(base).key, append, identity, next_generation, revision,
                       transfer::move(value), count, transfer::move(added), transfer::move(recipe));
    }
    bool current(LeftAccess access) const noexcept {
        auto found = values_.find(access.key);
        return found != values_.end() && access.token &&
               found->second.published->token == access.token;
    }
    std::variant<ir::FrozenLeftRef, LeftReceipt> resolve(LeftAccess access, ir::MessageBatch right,
                                                         ir::ActiveInput active) const {
        auto found = values_.find(access.key);
        if (found == values_.end() || found->second.published->token != access.token ||
            !access.token)
            return LeftReceipt{LeftCode::stale, "native left token stale"};
        if (!right)
            return LeftReceipt{LeftCode::schema, "missing right batch"};
        if (active)
            for (auto slice : active->slices())
                for (auto message : slice.messages())
                    if (found->second.ids.contains(message.message_id))
                        return LeftReceipt{LeftCode::schema,
                                           "active right overlaps frozen left identity"};
        for (auto message : ir::MessageRange(right))
            if (found->second.ids.contains(message.message_id))
                return LeftReceipt{LeftCode::schema, "right overlaps frozen left identity"};
        return found->second.published->value;
    }
    std::variant<ir::FrozenLeftRef, LeftReceipt> resolve(LeftAccess access,
                                                         ir::MessageBatch right) const {
        return resolve(transfer::move(access), transfer::move(right), {});
    }

    LeftReceipt forget(LeftAccess access) noexcept {
        auto found = values_.find(access.key);
        if (!valid(&access.key))
            return {LeftCode::invalid, "invalid native left scope"};
        if (found == values_.end() || found->second.published->token != access.token)
            return {LeftCode::stale, "native left base changed"};
        forget(&found->second);
        values_.erase(found);
        return {};
    }
    void erase_endpoint(std::string const* endpoint) noexcept {
        for (auto it = values_.begin(); it != values_.end();) {
            if (it->first.endpoint == *endpoint) {
                forget(&it->second);
                values_.erase(it++);
            } else
                ++it;
        }
    }
    void retain(std::set<std::string, std::less<>> const* endpoints) noexcept {
        for (auto it = values_.begin(); it != values_.end();) {
            if (!endpoints->contains(it->first.endpoint)) {
                forget(&it->second);
                values_.erase(it++);
            } else
                ++it;
        }
    }
    void clear() noexcept {
        for (auto it = values_.begin(); it != values_.end(); ++it)
            forget(&it->second);
        values_.clear();
    }
};
}
