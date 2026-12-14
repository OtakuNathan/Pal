#pragma once
#include "pal_native/model_host_values.hpp"
#include "budget_values.hpp"
#include "left_table.hpp"
#include "replay_guard.hpp"
#include <openssl/sha.h>
#include <array>
#include <map>
#include <span>

namespace pal::native_v1::model::budget {
inline Reply reply_error(ir::Error error) noexcept {
    auto code = error.kind == ir::ErrorKind::limit    ? Code::limit
                : error.kind == ir::ErrorKind::syntax ? Code::syntax
                                                      : Code::schema;
    return {code, error.diagnostic};
}

// A fingerprint is an equality receipt, not a wire token. Select exactly
// the existing Python boundary fields; IDs, state, source replay and other
// local metadata do not grant prefix equality.
using Fingerprint = std::array<unsigned char, SHA256_DIGEST_LENGTH>;
inline ir::Result<Fingerprint> fingerprint(ir::MessageView message) {
    auto encoded = ir::encode_semantic_message(message);
    if (auto* error = std::get_if<ir::Error>(&encoded))
        return *error;
    auto value = std::move(std::get<0>(encoded));
    ir::Json content;
    if (message.replay) {
        auto& replay = value.at("replay");
        content = ir::Json::array(
            {std::move(replay.at("wire_shape")), std::move(replay.at("endpoint_id")),
             std::move(replay.at("model_id")), std::move(replay.at("payload"))});
    } else
        content = std::move(value.at("parts"));
    auto effort = message.effort_identity();
    ir::Json proof = ir::Json::array(
        {std::move(value.at("role")), message.prompt_region == ir::Region::active_dynamic,
         message.instruction_scope == ir::Scope::persistent ? "persistent" : "next_user_message",
         std::move(content), std::move(effort)});
    if (auto error = ir::validate_wire_json(proof))
        return *error;
    auto bytes = proof.dump();
    Fingerprint result{};
    if (!SHA256(reinterpret_cast<unsigned char const*>(bytes.data()), bytes.size(), result.data()))
        return schema("native budget fingerprint unavailable");
    return result;
}
struct Fact {
    Fingerprint identity{};
    Size size;
    bool scoped = false, user = false;
};
inline bool python_equal(ir::Json const& a, ir::Json const& b) noexcept;
struct SegmentFacts;
// Genuine immutable shared lifetime: a boundary may retain these small
// facts after the current recipe has been replaced. It never retains a
// mutable reference or the original message payload.
using Segment = std::shared_ptr<const SegmentFacts>;
struct SegmentFacts {
    std::vector<Fact> facts;
    // A stable aggregate references exact immutable per-batch facts instead
    // of duplicating their fingerprints. Only changed L needs to build this.
    std::vector<Segment> pieces;
    std::vector<std::size_t> ends;
    replay::Summary replay;
    Size all, persistent, after_last_user;
    std::optional<std::size_t> last_user;
    std::size_t count() const noexcept {
        return ends.empty() ? facts.size() : ends.back();
    }
    Fact const& local_fact(std::size_t index) const noexcept {
        if (ends.empty())
            return facts[index];
        auto i = static_cast<std::size_t>(std::upper_bound(ends.begin(), ends.end(), index) -
                                          ends.begin());
        return pieces[i]->local_fact(index - (i ? ends[i - 1] : 0));
    }
};
inline ir::Result<Segment> segment_facts(ir::MessageRange messages) {
    SegmentFacts candidate;
    candidate.facts.reserve(messages.size());
    for (std::size_t i = 0; i < messages.size(); ++i) {
        auto const& message = messages[i];
        candidate.replay.add(message, python_equal);
        auto measured = measure_message(message);
        if (auto* error = std::get_if<ir::Error>(&measured))
            return *error;
        auto id = fingerprint(message);
        if (auto* error = std::get_if<ir::Error>(&id))
            return *error;
        Fact fact{std::get<0>(id), std::get<0>(measured),
                  message.instruction_scope == ir::Scope::next_user_message,
                  user_boundary(message)};
        if (auto error = sum(candidate.all, fact.size))
            return *error;
        if (!fact.scoped)
            if (auto error = sum(candidate.persistent, fact.size))
                return *error;
        if (fact.user)
            candidate.last_user = i;
        candidate.facts.push_back(std::move(fact));
    }
    for (std::size_t i = 0; i < candidate.facts.size(); ++i) {
        auto const& fact = candidate.facts[i];
        if (fact.scoped && candidate.last_user && i < *candidate.last_user)
            continue;
        if (auto error = sum(candidate.after_last_user, fact.size))
            return *error;
    }
    return Segment(std::make_shared<const SegmentFacts>(std::move(candidate)));
}
// Merge derived facts in message order. Replay route and payload error
// precedence must remain identical to the original segment-by-segment guard.
inline ir::Result<Segment> aggregate_stable(std::vector<Segment> parts) {
    SegmentFacts candidate;
    candidate.pieces.reserve(parts.size());
    candidate.ends.reserve(parts.size());
    std::size_t pos = 0;
    bool payload_issue = false;
    for (auto const& part : parts) {
        if (!part)
            return schema("missing native budget facts");
        if (!part->count())
            continue;
        if (part->count() > std::numeric_limits<std::size_t>::max() - pos)
            return limit();
        if (auto error = sum(candidate.all, part->all))
            return *error;
        if (auto error = sum(candidate.persistent, part->persistent))
            return *error;
        if (part->last_user)
            candidate.last_user = pos + *part->last_user;
        candidate.replay.history.merge(part->replay.history);
        candidate.replay.efforts.insert(part->replay.efforts.begin(), part->replay.efforts.end());
        for (auto const& route : part->replay.routes)
            if (std::find(candidate.replay.routes.begin(), candidate.replay.routes.end(), route) ==
                candidate.replay.routes.end())
                candidate.replay.routes.push_back(route);
        if (!payload_issue &&
            (part->replay.invalid_payload_window || !part->replay.valid_payload)) {
            candidate.replay.invalid_payload_window = part->replay.invalid_payload_window;
            candidate.replay.valid_payload = part->replay.valid_payload;
            payload_issue = true;
        }
        pos += part->count();
        candidate.pieces.push_back(part);
        candidate.ends.push_back(pos);
    }
    pos = 0;
    for (auto const& part : candidate.pieces) {
        auto end = pos + part->count();
        auto size = (!candidate.last_user || *candidate.last_user < pos) ? part->all
                    : *candidate.last_user >= end                        ? part->persistent
                                                                         : part->after_last_user;
        if (auto error = sum(candidate.after_last_user, size))
            return *error;
        pos = end;
    }
    return Segment(std::make_shared<const SegmentFacts>(std::move(candidate)));
}
struct Sequence {
    std::vector<Segment> segments;
    std::size_t count = 0;
    ir::Status append(Segment segment) {
        if (!segment)
            return schema("missing native budget facts");
        if (segment->count() > std::numeric_limits<std::size_t>::max() - count)
            return limit();
        count += segment->count();
        if (segment->count() != 0)
            segments.push_back(std::move(segment));
        return {};
    }
};
// Exact cached semantic measurement of one admitted request. Recovery
// appends only new segment facts and recomputes scoped visibility.
struct RetainedBudgetContext {
    std::string scope;
    BoundarySelection boundary;
    replay::GuardUse guard;
};
struct RecoveryFacts {
    Sequence sequence;
    Size surface;
    std::size_t start;
    Tokens baseline;
    bool matched, surface_nonempty;
    std::optional<HostRecoveryRules> rules{};
    std::optional<RetainedBudgetContext> context{};
    UsagePrefix usage{};
    std::uint64_t generation_call = 0;
};
inline bool prefix_matches(Sequence const& current, Sequence const& prefix) noexcept {
    if (current.count < prefix.count)
        return false;
    std::size_t i = 0, j = 0, a = 0, b = 0, remaining = prefix.count;
    while (remaining) {
        auto const& x = current.segments[i];
        auto const& y = prefix.segments[j];
        auto n = std::min(x->count() - a, y->count() - b);
        if (x != y || a != b) {
            for (std::size_t k = 0; k < n; ++k)
                if (x->local_fact(a + k).identity != y->local_fact(b + k).identity)
                    return false;
        }
        remaining -= n;
        a += n;
        b += n;
        if (a == x->count()) {
            ++i;
            a = 0;
        }
        if (b == y->count()) {
            ++j;
            b = 0;
        }
    }
    return true;
}
inline ir::Result<Size> measure_tail(Sequence const& value, std::size_t start) noexcept {
    if (start > value.count)
        return schema("invalid native budget tail");
    std::optional<std::size_t> last_user;
    std::size_t pos = 0;
    for (auto const& part : value.segments) {
        if (part->last_user && pos + *part->last_user >= start)
            last_user = pos + *part->last_user;
        pos += part->count();
    }
    Size total;
    pos = 0;
    for (auto const& part : value.segments) {
        auto end = pos + part->count();
        if (end <= start) {
            pos = end;
            continue;
        }
        auto first = start > pos ? start - pos : 0;
        if (first == 0) {
            auto batch = (!last_user || *last_user < pos) ? part->all
                         : *last_user >= end              ? part->persistent
                                                          : part->after_last_user;
            if (auto error = sum(total, batch))
                return *error;
        } else {
            for (std::size_t i = first; i < part->count(); ++i) {
                auto const& fact = part->local_fact(i);
                if (fact.scoped && last_user && pos + i < *last_user)
                    continue;
                if (auto error = sum(total, fact.size))
                    return *error;
            }
        }
        pos = end;
    }
    return total;
}
inline bool native_window(Sequence const& value) noexcept {
    return std::any_of(value.segments.begin(), value.segments.end(),
                       [](auto const& part) { return part->all.native_window; });
}
inline Reply guard_semantic_request(ir::RequestRef request, replay::HistoryAdmission admission) {
    if (!request)
        return {Code::invalid, "missing native semantic request"};
    auto const& policy = request->policy;
    if (policy.thinking_selection != ir::ThinkingSelection::configured)
        return {Code::request_feature, "configured thinking policy required"};
    if (policy.thinking_budget_tokens && !admission.manual_budget)
        return {Code::request_feature, "manual thinking budget not supported"};
    if (policy.reasoning_context && !admission.reasoning_context)
        return {Code::request_feature, "reasoning context not supported"};
    if (!request->request_instructions.empty() && !admission.root_instructions)
        return {Code::request_feature, "request-scoped instructions not supported"};
    if (policy.tool_choice != "auto" && policy.tool_choice != "omit" &&
        policy.tool_choice != "required" && policy.tool_choice != "none")
        return {Code::request_feature, "unsupported tool choice"};
    if (policy.tool_choice == "required" && ir::tool_definitions(request->tools).empty())
        return {Code::request_feature, "required tool choice without definitions"};
    return {};
}
inline Reply guard_replay(Sequence const& sequence, replay::Policy const& policy, bool check_route,
                          bool check_payload,
                          std::optional<replay::HistoryAdmission> history = {}) {
    if (history)
        for (auto const& segment : sequence.segments)
            if (auto issue = segment->replay.history.issue(policy, *history); !issue.empty())
                return {Code::history_feature, issue};
    if (check_route) {
        for (auto const& segment : sequence.segments)
            if (segment->replay.effort_issue(policy) != replay::Issue::none)
                return {Code::effort_binding, "retained effort update route or level"};
        for (auto const& segment : sequence.segments) {
            switch (segment->replay.route_issue(policy)) {
            case replay::Issue::window_schema:
                return {Code::window_schema, "invalid native compaction window"};
            case replay::Issue::window_origin:
                return {Code::window_origin, "native compaction window origin"};
            case replay::Issue::opaque_binding:
                return {Code::opaque_binding, "opaque continuation route"};
            default:
                break;
            }
        }
    }
    if (check_payload)
        for (auto const& segment : sequence.segments) {
            if (segment->replay.invalid_payload_window)
                return {Code::window_schema, "invalid native compaction window"};
            if (!segment->replay.valid_payload)
                return {Code::replay_payload,
                        "native continuation structural or accepted call inventory mismatch"};
        }
    return {};
}
// Python dict/list equality ignores object key order, and Python numeric
// values compare by value (including booleans). Keep this distinct from the
// repr-based message fingerprint contract.
inline bool number_like(ir::Json const& v) noexcept {
    return v.is_number() || v.is_boolean();
}
inline bool negative_integer(ir::Json const& v) noexcept {
    return !v.is_boolean() && !v.is_number_unsigned() && v.is_number_integer() &&
           v.get<std::int64_t>() < 0;
}
inline std::uint64_t unsigned_value(ir::Json const& v) noexcept {
    return v.is_boolean()           ? std::uint64_t(v.get<bool>())
           : v.is_number_unsigned() ? v.get<std::uint64_t>()
                                    : static_cast<std::uint64_t>(v.get<std::int64_t>());
}
inline bool floating_integer_equal(double number, ir::Json const& integer) noexcept {
    if (!std::isfinite(number) || std::trunc(number) != number)
        return false;
    if (negative_integer(integer))
        return number >= -0x1p63 && number < 0 &&
               static_cast<std::int64_t>(number) == integer.get<std::int64_t>();
    return number >= 0 && number < 0x1p64 &&
           static_cast<std::uint64_t>(number) == unsigned_value(integer);
}
inline bool python_equal(ir::Json const& a, ir::Json const& b) noexcept {
    if (a.is_object() && b.is_object()) {
        if (a.size() != b.size())
            return false;
        for (auto it = a.begin(); it != a.end(); ++it) {
            auto other = b.find(it.key());
            if (other == b.end() || !python_equal(*it, *other))
                return false;
        }
        return true;
    }
    if (a.is_array() && b.is_array()) {
        if (a.size() != b.size())
            return false;
        for (std::size_t i = 0; i < a.size(); ++i)
            if (!python_equal(a[i], b[i]))
                return false;
        return true;
    }
    if (number_like(a) && number_like(b)) {
        if (a.is_number_float() && b.is_number_float())
            return a.get<double>() == b.get<double>();
        if (a.is_number_float())
            return floating_integer_equal(a.get<double>(), b);
        if (b.is_number_float())
            return floating_integer_equal(b.get<double>(), a);
        if (negative_integer(a) || negative_integer(b))
            return negative_integer(a) && negative_integer(b) &&
                   a.get<std::int64_t>() == b.get<std::int64_t>();
        return unsigned_value(a) == unsigned_value(b);
    }
    return a.type() == b.type() && a == b;
}
inline bool tools_equal(std::span<ir::ToolDefinition const> a,
                        std::span<ir::ToolDefinition const> b) noexcept {
    if (a.size() != b.size())
        return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (a[i].name != b[i].name || a[i].description != b[i].description ||
            !python_equal(a[i].input_schema, b[i].input_schema))
            return false;
    return true;
}

struct PolicyPartition {
    std::string tool_choice;
    std::optional<ir::Thinking> thinking;
    std::optional<std::uint64_t> thinking_budget;
    auto operator<=>(PolicyPartition const&) const = default;
};
inline PolicyPartition partition(ir::Policy const& policy) {
    return {policy.tool_choice, policy.thinking_level, policy.thinking_budget_tokens};
}
struct ProfileBoundary {
    BoundaryProfile profile;
    PolicyPartition policy;
    auto operator<=>(ProfileBoundary const&) const = default;
};
using BoundaryIdentity = std::variant<std::string, ProfileBoundary>;
template <class Variant> inline bool boundary_empty(Variant const& value) noexcept {
    auto* legacy = std::get_if<std::string>(&value);
    return legacy && legacy->empty();
}
inline bool valid_boundary(BoundarySelection const& value) noexcept {
    if (auto* legacy = std::get_if<std::string>(&value))
        return legacy->size() <= 4096;
    auto const& profile = std::get<BoundaryProfile>(value);
    return profile.generation && profile.configuration.size() == 64 &&
           std::all_of(profile.configuration.begin(), profile.configuration.end(), [](char ch) {
               return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
           });
}
inline ir::Result<BoundaryIdentity> resolve_boundary(BoundarySelection selection,
                                                     PolicyPartition policy) {
    if (auto* legacy = std::get_if<std::string>(&selection))
        return BoundaryIdentity(std::move(*legacy));
    if (policy.tool_choice.size() > 4096)
        return schema("invalid native budget tool partition");
    return BoundaryIdentity(
        ProfileBoundary{std::move(std::get<BoundaryProfile>(selection)), std::move(policy)});
}
struct UsageFacts {
    LeftKey key;
    Sequence prefix;
    ir::ToolBatch tools;
    std::optional<ir::ReasoningContext> reasoning;
    std::string instructions;
    PolicyPartition policy;
    std::optional<replay::CatalogBinding> catalogue{};
};
class Book {
    struct Stable {
        ir::MessageBatch::Identity source;
        Segment facts;
    };
    using StablePieces = std::vector<std::pair<ir::MessageSlice::Identity, Segment>>;
    struct Recipe {
        std::string preamble_bytes;
        Segment preamble;
        std::shared_ptr<const StablePieces> stable;
        std::optional<ir::StableBatchList::Identity> stable_identity;
        Segment stable_aggregate;
        std::optional<Stable> active;
        std::optional<ir::FrozenInput::Identity> active_identity;
        std::shared_ptr<StablePieces const> active_slices;
        std::uint64_t ordinal = 0;
    };
    struct BoundaryKey {
        LeftKey key;
        BoundaryIdentity identity;
        auto operator<=>(BoundaryKey const&) const = default;
    };
    struct Boundary {
        Sequence prefix;
        ir::ToolBatch tools;
        std::optional<ir::ReasoningContext> reasoning;
        std::string instructions;
        std::uint64_t tokens = 0, ordinal = 0;
    };
    struct Prepared {
        Recipe recipe;
        Sequence sequence;
        ir::RequestRef request;
        bool frozen_tools;
        BoundaryIdentity boundary;
        std::size_t stable_prepared = 0;
    };
    std::map<LeftKey, Recipe> recipes_;
    std::map<BoundaryKey, Boundary> boundaries_;
    ir::ToolBatch sized_tools_{};
    ir::MessageBatch empty_suffix_{}; // Reused immutable empty authored suffix on this owner.
    Size tool_size_{};
    std::size_t capacity_;
    std::uint64_t ordinal_ = 1;
    static bool valid(Input const& input) noexcept {
        return !input.key.endpoint.empty() && input.key.endpoint.size() <= 512 &&
               input.key.scope.size() <= 512 && valid_boundary(input.boundary) &&
               (!input.key.scope.empty() || boundary_empty(input.boundary)) &&
               input.stable.size() <= 4096;
    }
    template <class Map> void evict(Map& values) {
        if (values.size() < capacity_)
            return;
        auto old = std::min_element(values.begin(), values.end(), [](auto const& a, auto const& b) {
            return a.second.ordinal < b.second.ordinal;
        });
        values.erase(old);
    }
    ir::Result<ir::RequestRef> assemble_surface(Surface surface, ir::ToolBatch tools,
                                                std::vector<replay::MessageSlot> slots) {
        ir::MessageBatch messages;
        if (surface.suffix.empty()) {
            if (!slots.empty())
                return schema("message slots without authored suffix");
            if (!empty_suffix_) {
                auto empty = ir::NativeValues::seal_messages({});
                if (auto* error = std::get_if<ir::Error>(&empty))
                    return *error;
                empty_suffix_ = std::move(std::get<0>(empty));
            }
            messages = empty_suffix_;
        } else {
            auto parsed = ir::parse_json(surface.suffix);
            if (auto* error = std::get_if<ir::Error>(&parsed))
                return *error;
            auto suffix = std::move(std::get<0>(parsed));
            auto decoded = replay::decode_message_slots(std::move(suffix), std::move(slots));
            if (auto* error = std::get_if<ir::Error>(&decoded))
                return *error;
            messages = std::move(std::get<0>(decoded));
        }
        return ir::NativeValues::seal_request(
            {std::move(messages), std::move(tools), std::move(surface.policy),
             std::move(surface.model_hint), std::move(surface.logical_scope_id),
             std::move(surface.request_instructions)});
    }
    ir::Result<Prepared> prepare(Input input, ir::RequestRef retained = {}) {
        if (!valid(input))
            return schema("invalid native budget identity");
        Prepared value;
        if (retained) {
            if (retained->left || !input.right.empty() || input.surface || input.right_batch ||
                !input.stable.empty() || retained->frozen_input != input.frozen_input ||
                retained->active_input != input.active_input)
                return schema("invalid native prepared budget input");
            value.request = std::move(retained);
            value.frozen_tools = true;
        } else if (input.surface) {
            if (!input.right.empty() || input.resolved_policy)
                return schema("conflicting typed and legacy request surface");
            value.frozen_tools = bool(input.frozen_tools);
            auto assembled =
                assemble_surface(std::move(*input.surface), std::move(input.frozen_tools),
                                 std::move(input.message_slots));
            if (auto* error = std::get_if<ir::Error>(&assembled))
                return *error;
            value.request = std::move(std::get<0>(assembled));
        } else {
            value.frozen_tools = bool(input.frozen_tools);
            auto right = replay::decode_request_envelope(
                input.right, std::move(input.message_slots), {}, std::move(input.frozen_tools), {},
                input.resolved_policy);
            if (auto* error = std::get_if<ir::Error>(&right))
                return *error;
            value.request = std::move(std::get<0>(right));
        }
        auto identity =
            resolve_boundary(std::move(input.boundary), partition(value.request->policy));
        if (auto* error = std::get_if<ir::Error>(&identity))
            return *error;
        value.boundary = std::move(std::get<0>(identity));
        auto previous = recipes_.find(input.key);
        auto& recipe = value.recipe;
        recipe.preamble_bytes = std::move(input.preamble);
        if (previous != recipes_.end() && previous->second.preamble_bytes == recipe.preamble_bytes)
            recipe.preamble = previous->second.preamble;
        else {
            auto p = ir::parse_json(recipe.preamble_bytes);
            if (auto* error = std::get_if<ir::Error>(&p))
                return *error;
            auto batch = ir::decode_messages(std::move(std::get<0>(p)));
            if (auto* error = std::get_if<ir::Error>(&batch))
                return *error;
            auto source = std::move(std::get<0>(batch));
            auto facts = segment_facts(source);
            if (auto* error = std::get_if<ir::Error>(&facts))
                return *error;
            recipe.preamble = std::move(std::get<0>(facts));
            value.stable_prepared = source->size();
        }
        if (auto error = value.sequence.append(recipe.preamble))
            return *error;
        if (input.frozen_input && (input.right_batch || !input.stable.empty()))
            return schema("conflicting detached budget prefix");
        if (input.active_input && input.right_batch)
            return schema("conflicting native active budget inputs");
        auto* prior = previous == recipes_.end() ? nullptr : &previous->second;
        if (prior && prior->stable_identity && prior->stable_identity->matches(input.stable) &&
            !input.frozen_input) {
            recipe.stable_identity = prior->stable_identity;
            recipe.stable = prior->stable;
            recipe.stable_aggregate = prior->stable_aggregate;
            if (auto error = value.sequence.append(recipe.stable_aggregate))
                return *error;
        } else {
            StablePieces pieces;
            pieces.reserve(input.stable.size() +
                           (input.frozen_input ? input.frozen_input->slices().size() : 0));
            const bool aggregate = input.stable.has_series() && !input.frozen_input;
            auto add_stable = [&](ir::MessageSlice::View slice) -> ir::Status {
                auto i = pieces.size();
                Segment facts;
                if (prior && prior->stable && i < prior->stable->size() &&
                    (*prior->stable)[i].first.matches(slice))
                    facts = (*prior->stable)[i].second;
                else {
                    auto built = segment_facts(slice.messages());
                    if (auto* error = std::get_if<ir::Error>(&built))
                        return *error;
                    facts = std::get<0>(std::move(built));
                    if (slice.messages().size() >
                        std::numeric_limits<std::size_t>::max() - value.stable_prepared)
                        return limit();
                    value.stable_prepared += slice.messages().size();
                }
                if (!aggregate)
                    if (auto error = value.sequence.append(facts))
                        return error;
                pieces.emplace_back(slice.identity(), std::move(facts));
                return {};
            };
            for (std::size_t i = 0; i < input.stable.size(); ++i) {
                auto const& source = input.stable[i];
                if (!source)
                    return schema("missing native budget stable pin");
                auto range = ir::MessageSlice::select(source, 0, source->size());
                if (auto* error = std::get_if<ir::Error>(&range))
                    return *error;
                if (auto error = add_stable(std::get<ir::MessageSlice>(range).view()))
                    return *error;
            }
            if (input.frozen_input)
                for (auto const& slice : input.frozen_input->slices())
                    if (auto error = add_stable(slice))
                        return *error;
            if (aggregate) {
                std::vector<Segment> parts;
                parts.reserve(pieces.size());
                for (auto const& piece : pieces)
                    parts.push_back(piece.second);
                auto combined = aggregate_stable(std::move(parts));
                if (auto* error = std::get_if<ir::Error>(&combined))
                    return *error;
                recipe.stable_aggregate = std::move(std::get<0>(combined));
                recipe.stable_identity = input.stable.identity();
                if (auto error = value.sequence.append(recipe.stable_aggregate))
                    return *error;
            }
            recipe.stable = std::make_shared<const StablePieces>(std::move(pieces));
        }
        // The owner-issued active value is already a sealed native segment.
        // Keep its facts by exact pin identity; never merge it into the authored
        // suffix or re-fingerprint it for the same request/usage boundary.
        if (input.right_batch) {
            auto source = std::move(input.right_batch);
            Segment facts;
            if (previous != recipes_.end() && previous->second.active &&
                previous->second.active->source.matches(source))
                facts = previous->second.active->facts;
            else {
                for (auto const& message : *source)
                    for (auto const& part : message.parts)
                        if (std::holds_alternative<ir::ArtifactRef>(part))
                            return schema("unresolved artifact at request boundary");
                auto built = segment_facts(source);
                if (auto* error = std::get_if<ir::Error>(&built))
                    return *error;
                facts = std::move(std::get<0>(built));
            }
            if (auto error = value.sequence.append(facts))
                return *error;
            recipe.active.emplace(Stable{source.identity(), std::move(facts)});
        }
        if (input.active_input) {
            auto pin = input.active_input.pin();
            if (prior && prior->active_identity && prior->active_identity->matches(pin) &&
                prior->active_slices) {
                recipe.active_identity = prior->active_identity;
                recipe.active_slices = prior->active_slices;
            } else {
                StablePieces pieces;
                pieces.reserve(input.active_input->slices().size());
                for (auto const& slice : input.active_input->slices()) {
                    Segment facts;
                    if (prior && prior->active_slices) {
                        auto const& prior_pieces = *prior->active_slices;
                        auto matches = [&](auto const& part) { return part.first.matches(slice); };
                        if (pieces.size() < prior_pieces.size() &&
                            matches(prior_pieces[pieces.size()]))
                            facts = prior_pieces[pieces.size()].second;
                        else {
                            auto found =
                                std::find_if(prior_pieces.begin(), prior_pieces.end(), matches);
                            if (found != prior_pieces.end())
                                facts = found->second;
                        }
                    }
                    if (!facts) {
                        auto built = segment_facts(slice.messages());
                        if (auto* error = std::get_if<ir::Error>(&built))
                            return *error;
                        facts = std::get<0>(std::move(built));
                    }
                    pieces.emplace_back(slice.identity(), std::move(facts));
                }
                recipe.active_identity = pin.identity();
                recipe.active_slices = std::make_shared<StablePieces const>(std::move(pieces));
            }
            for (auto const& part : *recipe.active_slices)
                if (auto error = value.sequence.append(part.second))
                    return *error;
        }
        if (!value.request->messages->empty()) {
            auto facts = segment_facts(value.request->messages);
            if (auto* error = std::get_if<ir::Error>(&facts))
                return *error;
            if (auto error = value.sequence.append(std::move(std::get<0>(facts))))
                return *error;
        }
        return value;
    }
    ir::Result<Size> measure_surface(Prepared const& value, bool matched,
                                     std::string_view instructions) {
        if (matched)
            return measure_tools({}, instructions);
        auto tools = ir::tool_definitions(value.request->tools);
        if (!value.frozen_tools)
            return measure_tools(tools, instructions);
        auto result = measure_tools({}, instructions);
        if (auto* error = std::get_if<ir::Error>(&result))
            return *error;
        if (sized_tools_ != value.request->tools) {
            auto measured = measure_tools(tools, {});
            if (auto* error = std::get_if<ir::Error>(&measured))
                return *error;
            tool_size_ = std::get<Size>(measured);
            sized_tools_ = value.request->tools;
        }
        if (auto error = sum(std::get<Size>(result), tool_size_))
            return *error;
        return result;
    }
    void commit_recipe(LeftKey key, Recipe recipe) {
        if (key.scope.empty())
            return;
        auto found = recipes_.find(key);
        if (found != recipes_.end())
            recipe.ordinal = found->second.ordinal;
        else {
            evict(recipes_);
            recipe.ordinal = ordinal_++;
        }
        recipes_.insert_or_assign(std::move(key), std::move(recipe));
    }

  public:
    explicit Book(std::size_t capacity = 256) : capacity_(std::max<std::size_t>(1, capacity)) {}
    Reply measure(Input input) {
        return measure_request(std::move(input)).reply;
    }
    MeasuredRequest measure_request(Input input, bool retain_usage = false,
                                    ir::RequestRef retained = {}, bool retain_recovery = false,
                                    std::optional<HostRecoveryRules> rules = {}) {
        auto active = input.active_input;
        auto generation_call = input.generation_call;
        if (ordinal_ >= std::numeric_limits<std::uint64_t>::max() - 2)
            return {Code::limit, "native budget ordinal exhausted"};
        auto key = input.key;
        // Keep the owning guard separate from the request consumed by prepare.
        auto guard_request = std::move(input.replay_policy);
        std::optional<replay::LegacyGuard> decoded_policy;
        replay::Policy const* policy = nullptr;
        bool check_route = false, check_payload = false;
        std::optional<replay::HistoryAdmission> history;
        if (auto* encoded = std::get_if<std::string>(&guard_request)) {
            if (!encoded->empty()) {
                auto decoded = replay::decode_policy(*encoded);
                if (auto* error = std::get_if<ir::Error>(&decoded))
                    return reply_error(*error);
                decoded_policy = std::move(std::get<0>(decoded));
                policy = &decoded_policy->policy;
                check_route = decoded_policy->check_route;
                check_payload = decoded_policy->check_payload;
            }
        } else {
            auto const& guard = std::get<replay::GuardUse>(guard_request);
            if (!guard.pin.valid())
                return {Code::invalid, "invalid native replay policy pin"};
            policy = &guard.pin.policy();
            check_route = guard.check_route;
            check_payload = guard.check_payload;
            history = guard.history;
        }
        if (policy && policy->target.endpoint != key.endpoint)
            return {Code::invalid, "native replay policy endpoint mismatch"};
        std::optional<RetainedBudgetContext> context;
        if (retain_recovery) {
            if (auto* guard = std::get_if<replay::GuardUse>(&guard_request);
                guard && guard->pin.policy().catalog)
                context.emplace(RetainedBudgetContext{key.scope, input.boundary, *guard});
        }
        auto prepared = prepare(std::move(input), std::move(retained));
        if (auto* error = std::get_if<ir::Error>(&prepared))
            return reply_error(*error);
        auto value = std::move(std::get<0>(prepared));
        if (history) {
            auto guard = guard_semantic_request(value.request, *history);
            if (!guard)
                return guard;
        }
        if (policy) {
            auto guard = guard_replay(value.sequence, *policy, check_route, check_payload, history);
            if (!guard)
                return guard;
        }
        BoundaryKey bk{key, std::move(value.boundary)};
        auto found = boundaries_.find(bk);
        bool matched = !boundary_empty(bk.identity) && found != boundaries_.end() &&
                       found->second.reasoning == value.request->policy.reasoning_context &&
                       (found->second.tools == value.request->tools ||
                        tools_equal(ir::tool_definitions(found->second.tools),
                                    ir::tool_definitions(value.request->tools))) &&
                       prefix_matches(value.sequence, found->second.prefix);
        auto start = matched ? found->second.prefix.count : 0;
        auto measured = measure_tail(value.sequence, start);
        if (auto* error = std::get_if<ir::Error>(&measured))
            return reply_error(*error);
        auto size = std::get<0>(measured);
        auto instructions =
            matched && found->second.instructions == value.request->request_instructions
                ? std::string_view{}
                : std::string_view(value.request->request_instructions);
        auto extra = measure_surface(value, matched, instructions);
        if (auto* error = std::get_if<ir::Error>(&extra))
            return reply_error(*error);
        if (auto error = sum(size, std::get<0>(extra)))
            return reply_error(*error);
        auto tokens = token_count(
            size, start < value.sequence.count ||
                      (!matched && !ir::tool_definitions(value.request->tools).empty()) ||
                      !instructions.empty());
        if (auto* error = std::get_if<ir::Error>(&tokens))
            return reply_error(*error);
        auto growth = std::get<0>(tokens);
        auto baseline = matched ? found->second.tokens : 0;
        auto estimate = growth;
        if (!add(estimate, baseline))
            return reply_error(limit());
        auto result = Reply{Code::ok,
                            {},
                            estimate,
                            growth,
                            baseline,
                            matched,
                            size.image,
                            native_window(value.sequence),
                            value.stable_prepared};
        UsagePrefix prefix;
        if (retain_usage && !boundary_empty(bk.identity)) {
            prefix = std::make_shared<const UsageFacts>(
                UsageFacts{key, retain_recovery ? value.sequence : std::move(value.sequence),
                           value.request->tools, value.request->policy.reasoning_context,
                           value.request->request_instructions, partition(value.request->policy),
                           policy ? policy->catalog : std::nullopt});
        }
        RecoveryFactsRef recovery;
        if (retain_recovery) {
            const bool catalogue = context.has_value();
            recovery = std::make_shared<RecoveryFacts const>(RecoveryFacts{
                std::move(value.sequence), std::get<Size>(extra), start, baseline, matched,
                (!matched && !ir::tool_definitions(value.request->tools).empty()) ||
                    !instructions.empty(),
                rules, std::move(context), catalogue ? std::move(prefix) : UsagePrefix{},
                generation_call});
        }
        commit_recipe(std::move(key), std::move(value.recipe));
        return {result,
                std::move(value.request),
                std::move(bk.key.endpoint),
                std::move(prefix),
                std::move(active),
                std::move(recovery)};
    }
    Reply remember(Remember input) {
        if (boundary_empty(input.input.boundary) || input.input.key.scope.empty())
            return {Code::invalid, "missing native budget boundary"};
        if (ordinal_ >= std::numeric_limits<std::uint64_t>::max() - 2)
            return {Code::limit, "native budget ordinal exhausted"};
        auto key = input.input.key;
        auto prepared = prepare(std::move(input.input));
        if (auto* error = std::get_if<ir::Error>(&prepared))
            return reply_error(*error);
        auto value = std::move(std::get<0>(prepared));
        BoundaryKey bk{key, std::move(value.boundary)};
        Boundary candidate{std::move(value.sequence),
                           value.request->tools,
                           value.request->policy.reasoning_context,
                           value.request->request_instructions,
                           input.tokens,
                           0};
        auto reply = finish_usage(std::move(bk), std::move(candidate), std::move(input.response),
                                  std::move(input.response_pin));
        if (reply) {
            commit_recipe(std::move(key), std::move(value.recipe));
            reply.prepared_stable = value.stable_prepared;
        }
        return reply;
    }
    Reply remember_usage(RememberUsage input) {
        if (!input.prefix || boundary_empty(input.boundary) || !valid_boundary(input.boundary))
            return {Code::invalid, "invalid measured usage boundary"};
        if (ordinal_ >= std::numeric_limits<std::uint64_t>::max() - 2)
            return {Code::limit, "native budget ordinal exhausted"};
        auto const& p = *input.prefix;
        auto identity = resolve_boundary(std::move(input.boundary), p.policy);
        if (auto* error = std::get_if<ir::Error>(&identity))
            return reply_error(*error);
        return finish_usage({p.key, std::move(std::get<0>(identity))},
                            {p.prefix, p.tools, p.reasoning, p.instructions, input.tokens, 0},
                            std::move(input.response), std::move(input.response_pin));
    }

  private:
    Reply finish_usage(BoundaryKey bk, Boundary boundary, std::string response,
                       ir::ResponseRef pin) {
        std::optional<ir::Message> legacy;
        if (!pin) {
            auto parsed = ir::parse_json(response);
            if (auto* error = std::get_if<ir::Error>(&parsed))
                return reply_error(*error);
            auto message = ir::decode_message(std::move(std::get<0>(parsed)));
            if (auto* error = std::get_if<ir::Error>(&message))
                return reply_error(*error);
            legacy.emplace(std::move(std::get<0>(message)));
        }
        // A native terminal is already a sealed semantic value. The usage
        // boundary consumes it directly and does not cross the JSON edge.
        auto const& message = pin ? pin->message : *legacy;
        auto facts = segment_facts(std::span<ir::Message const>(&message, 1));
        if (auto* error = std::get_if<ir::Error>(&facts))
            return reply_error(*error);
        if (auto error = boundary.prefix.append(std::move(std::get<0>(facts))))
            return reply_error(*error);
        auto found = boundaries_.find(bk);
        if (found != boundaries_.end())
            boundary.ordinal = found->second.ordinal;
        else {
            evict(boundaries_);
            boundary.ordinal = ordinal_++;
        }
        boundaries_.insert_or_assign(std::move(bk), std::move(boundary));
        return {Code::ok};
    }

  public:
    void erase_endpoint(std::string_view endpoint) {
        std::erase_if(recipes_, [&](auto const& item) { return item.first.endpoint == endpoint; });
        std::erase_if(boundaries_,
                      [&](auto const& item) { return item.first.key.endpoint == endpoint; });
    }
    void retain(std::set<std::string, std::less<>> const& endpoints) {
        std::erase_if(recipes_,
                      [&](auto const& item) { return !endpoints.contains(item.first.endpoint); });
        std::erase_if(boundaries_, [&](auto const& item) {
            return !endpoints.contains(item.first.key.endpoint);
        });
    }
    void clear() {
        sized_tools_ = {};
        recipes_.clear();
        boundaries_.clear();
    }
};
}
