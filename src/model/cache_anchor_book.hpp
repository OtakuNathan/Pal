#pragma once
#include "../include/pal_native/drain.hpp"
#include "left_segments.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "pal_native/cache_anchor_values.hpp"
#include "pal_native/legacy_request_record.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <map>
#include <limits>

namespace pal::native_v1::model::anchor {
using Tick = std::uint64_t;
inline Tick now() noexcept {
    return static_cast<Tick>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::steady_clock::now().time_since_epoch())
                                 .count());
}
using Key = std::array<std::string, 4>;
enum KeyPart : std::size_t { endpoint_key, scope_key, dialect_key, turn_key };
struct Read {
    std::uint64_t tokens = 0;
    bool reported = false;
};
inline Read read_fact(ir::Usage const* usage) {
    return {static_cast<std::uint64_t>(std::max<std::int64_t>(0, usage->cached_input_tokens)),
            std::find(usage->reported_fields.begin(), usage->reported_fields.end(),
                      "cached_input_tokens") != usage->reported_fields.end()};
}
struct Attempt {
    Key key;
    std::uint64_t sequence;
    std::string fingerprint, message_id;
};
struct Point {
    std::string message_id, fingerprint, shape;
    std::uint64_t tokens, position, ttl;
};
inline std::optional<Point> marker_point(GenerationEvidence const* evidence) {
    if (evidence->markers) {
        auto const* markers = &*evidence->markers;
        std::optional<Point> point;
        for (auto value = markers->points.cbegin(); value != markers->points.cend(); ++value)
            if (value->closed_anchor && (!point || value->message_position > point->position))
                point.emplace(Point{value->message_id, value->fingerprint,
                                    markers->root == CacheMarkerRoot::input ? "openai_response"
                                                                            : "openai_completion",
                                    value->prefix_tokens, value->message_position, 1800000});
        return point;
    }
    if (evidence->anthropic && evidence->anthropic->plan.anchor.submitted) {
        auto const* anchor = &evidence->anthropic->plan.anchor;
        auto const* fact = &*anchor->submitted;
        return Point{
            fact->message_id,     fact->fingerprint,
            "anthropic_messages", fact->tokens,
            fact->position,       anchor->ttl == anthropic_cache::Ttl::hour ? 3600000u : 300000u};
    }
    return {};
}
inline std::string dialect(GenerationEvidence const* evidence) {
    if (evidence->markers) {
        auto const* value = &*evidence->markers;
        if (value->gateway)
            return "openrouter_openai_explicit";
        return value->root == CacheMarkerRoot::input ? "openai_responses_explicit"
                                                     : "openai_chat_explicit";
    }
    if (evidence->anthropic)
        return evidence->anthropic->gateway ? "openrouter_anthropic_explicit"
                                            : "anthropic_explicit";
    return {};
}
inline std::variant<ir::FrozenInput, Failure> prefix(ir::RequestRef request, std::size_t count) {
    auto invalid = [] {
        return Failure{FailureKind::protocol, Extent::not_submitted,
                       "native anchor prefix extent changed"};
    };
    if (!request || !count)
        return invalid();
    struct Prefix {
        std::size_t remaining;
        std::vector<ir::InputRange> ranges;
        void append(ir::InputPin pin, std::size_t size) {
            auto take = std::min(size, remaining);
            if (take)
                ranges.push_back({transfer::move(pin), 0, take, {}});
            remaining -= take;
        }
    } draft{count, {}};
    if (request->frozen_input)
        draft.append(request->frozen_input, request->frozen_input->count);
    if (request->left && draft.remaining) {
        for (auto batch : transfer::Drain{left_segments(request->left)}) {
            if (!draft.remaining)
                break;
            if (!batch)
                return invalid();
            draft.append(batch, batch->size());
        }
    }
    if (request->active_input && draft.remaining)
        draft.append(request->active_input.pin(), request->active_input->count);
    if (request->messages && draft.remaining)
        draft.append(request->messages, request->messages->size());
    if (draft.remaining)
        return invalid();
    auto sealed = ir::NativeValues::compose_input(transfer::move(draft).ranges);
    if (std::holds_alternative<ir::FrozenInput>(sealed))
        return std::get<ir::FrozenInput>(transfer::move(sealed));
    return invalid();
}
// Evidence ledger, not a provider cache guarantee: one latest physical
// preparation per scope, original writer retained, a distinct later read
// observation required for confirmation. All mutation is on the FF owner.
class Book {
    struct Source {
        ir::RequestRef request;
        Context context;
        Point point;
        std::uint64_t writer;
        Tick submitted;
        std::optional<Tick> confirmed;
    };
    struct Record {
        std::uint64_t latest = 0, observed = 0;
        Tick touched = 0;
        std::optional<Source> source;
    };
    std::map<Key, Record> records_;
    std::size_t maximum_;
    static bool expired(Tick current, Tick earlier, Tick ttl) noexcept {
        return current < earlier || current - earlier > ttl;
    }
    void prune() {
        while (records_.size() >= maximum_) {
            auto const* oldest = &*records_.begin();
            for (auto current = std::next(records_.begin()); current != records_.end(); ++current)
                if (current->second.touched < oldest->second.touched)
                    oldest = &*current;
            records_.erase(oldest->first);
        }
    }

  public:
    explicit Book(std::size_t maximum) : maximum_(std::max<std::size_t>(1, maximum)) {}
    Book() : Book(256) {}

    std::optional<Attempt> prepared(std::uint64_t sequence, Candidate candidate,
                                    GenerationEvidence const* evidence, Tick at) {
        if (!sequence || !candidate.request || candidate.request->logical_scope_id.empty() ||
            candidate.context.transient)
            return {};
        auto selected_dialect = dialect(evidence);
        if (selected_dialect.empty())
            return {};
        Key key{std::exchange(candidate.endpoint, {}), candidate.request->logical_scope_id,
                transfer::move(selected_dialect),
                evidence->anthropic ? std::exchange(candidate.turn, {}) : std::string{}};
        if (!records_.contains(key))
            prune();
        auto* record = &records_[key];
        if (sequence < record->latest)
            return {};
        record->latest = sequence;
        record->touched = at;
        auto point = marker_point(evidence);
        if (!candidate.request->request_instructions.empty() &&
            (!evidence->markers || !evidence->markers->instructions_are_suffix))
            point.reset();
        if (!point || point->message_id.empty() || point->fingerprint.empty() ||
            point->position == std::numeric_limits<std::uint64_t>::max()) {
            record->source.reset();
            return {};
        }
        auto receipt = Attempt{key, sequence, point->fingerprint, point->message_id};
        if (!record->source || record->source->point.fingerprint != point->fingerprint ||
            record->source->point.message_id != point->message_id)
            record->source.emplace(Source{std::exchange(candidate.request, {}),
                                          transfer::move(candidate).context,
                                          *transfer::move(point),
                                          sequence,
                                          at,
                                          {}});
        return receipt;
    }
    void observe(Attempt receipt, Read read, Tick at) {
        auto found = records_.find(receipt.key);
        if (found == records_.end())
            return;
        auto* record = &found->second;
        if (record->latest != receipt.sequence || record->observed >= receipt.sequence ||
            !record->source)
            return;
        record->observed = receipt.sequence;
        record->touched = at;
        auto* source = &*record->source;
        if (source->confirmed || source->writer >= receipt.sequence ||
            source->point.fingerprint != receipt.fingerprint ||
            source->point.message_id != receipt.message_id || !source->point.tokens ||
            !read.reported || read.tokens < source->point.tokens)
            return;
        source->confirmed.emplace(at);
    }
    void renew(std::uint64_t sequence, Tick at) {
        for (auto entry = records_.begin(); entry != records_.end(); ++entry) {
            auto* record = &entry->second;
            if (record->latest != sequence || !record->source)
                continue;
            record->source->submitted = at;
            if (record->source->confirmed)
                record->source->confirmed.emplace(at);
            record->touched = at;
        }
    }
    void erase_endpoint(std::string endpoint) {
        for (auto entry = records_.begin(); entry != records_.end();) {
            if (entry->first[endpoint_key] == endpoint)
                records_.erase(entry++);
            else
                ++entry;
        }
    }
    void clear() {
        records_.clear();
    }
    Reply select(Query query, Tick at) {
        if (query.scope.empty())
            query.scope.assign("pal:resident");
        std::optional<std::pair<Key, Source>> selected;
        for (auto entry = records_.begin(); entry != records_.end(); ++entry) {
            auto* record = &entry->second;
            if (!record->source || entry->first[scope_key] != query.scope ||
                (!query.endpoint.empty() && entry->first[endpoint_key] != query.endpoint))
                continue;
            auto* source = &*record->source;
            if (query.confirmed_only && !source->confirmed)
                continue;
            auto timestamp = query.confirmed_only ? *source->confirmed : source->submitted;
            if (expired(at, timestamp, source->point.ttl)) {
                record->source.reset();
                continue;
            }
            if (!selected || source->submitted > selected->second.submitted ||
                (source->submitted == selected->second.submitted &&
                 source->writer > selected->second.writer))
                selected.emplace(entry->first, *source);
        }
        if (!selected)
            return std::monostate{};
        auto [key, source] = *transfer::move(selected);
        if (source.point.position >= std::numeric_limits<std::size_t>::max())
            return Failure{FailureKind::protocol, Extent::not_submitted,
                           "native anchor coordinate overflow"};
        auto value = prefix(source.request, static_cast<std::size_t>(source.point.position) + 1);
        if (std::holds_alternative<Failure>(value))
            return std::get<Failure>(transfer::move(value));
        auto selected_prefix = std::get<ir::FrozenInput>(transfer::move(value));
        std::string last;
        bool compact_scope_safe = true;
        for (auto slice : selected_prefix->slices()) {
            auto messages = slice.messages();
            if (!messages.empty())
                last.assign(messages[static_cast<std::ptrdiff_t>(messages.size() - 1)].message_id);
            for (auto message : messages) {
                if (message.semantic_kind != "pal_prompt_context" ||
                    message.role != ir::Role::developer)
                    continue;
                if (source.point.shape == "anthropic_messages" &&
                    message.instruction_scope == ir::Scope::next_user_message)
                    continue;
                // The model view may deliberately hide authored metadata. A missing
                // field is not proof that an authored turn instruction is reusable.
                if (message.context_author() == ir::ContextAuthor::no)
                    continue;
                if (message.context_scope_empty())
                    continue;
                compact_scope_safe = false;
            }
        }
        if (last != source.point.message_id)
            return Failure{FailureKind::protocol, Extent::not_submitted,
                           "native anchor message identity changed"};
        auto empty = ir::NativeValues::seal_messages({});
        if (auto* error = std::get_if<ir::Error>(&empty))
            return Failure{FailureKind::protocol, Extent::not_submitted,
                           std::string(error->diagnostic)};
        const ir::Request record{std::get<ir::MessageBatch>(transfer::move(empty)),
                                 source.request->tools,
                                 source.request->policy,
                                 source.request->model_hint,
                                 source.request->logical_scope_id,
                                 ""};
        auto shell = ir::encode_request_record(&record, std::exchange(source.context.metadata, {}));
        if (auto* error = std::get_if<ir::Error>(&shell))
            return Failure{FailureKind::protocol, Extent::not_submitted,
                           std::string(error->diagnostic)};
        return Selection{std::get<ir::Json>(transfer::move(shell)).dump(),
                         std::exchange(source.point.message_id, {}),
                         std::exchange(key[dialect_key], {}),
                         std::exchange(source.point.shape, {}),
                         transfer::move(selected_prefix),
                         source.request->tools,
                         source.confirmed && !expired(at, *source.confirmed, source.point.ttl),
                         compact_scope_safe};
    }
};
}
