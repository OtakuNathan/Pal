#pragma once
#include <cmath>
#include "semantic_draft.hpp"
#include <concepts>
#include <limits>
namespace pal::native_v1::model::shapes {
inline bool semantic_terminal(Observation const& o) noexcept {
    return std::holds_alternative<Completed>(o) || std::holds_alternative<Failure>(o) ||
           std::holds_alternative<Cancelled>(o) || std::holds_alternative<Counted>(o) ||
           std::holds_alternative<CompactionProposal>(o) ||
           std::holds_alternative<KeepaliveCompleted>(o);
}

// Most wire events produce a single observation. Allocate the tail only
// when an event commits multiple semantic receipts, preserving their order.
struct ObservationBatchCore {
    Observation first = Activity{};
    std::vector<Observation> tail;
    ObservationBatchCore() = default;
    template <class T>
        requires std::constructible_from<Observation, T>
    ObservationBatchCore(T value) : first(std::move(value)) {}
    ir::Status add_result(Observation value) {
        if (std::holds_alternative<Activity>(value))
            return {};
        if (semantic_terminal(tail.empty() ? first : tail.back()))
            return semantic_error("observation after semantic terminal");
        if (std::holds_alternative<Activity>(first))
            first = std::move(value);
        else
            tail.push_back(std::move(value));
        return {};
    }
};

inline ir::Result<ir::Json> parse_arguments_result(std::string_view raw) {
    auto parsed = ir::parse_json(raw.empty() ? "{}" : raw);
    if (auto* error = std::get_if<ir::Error>(&parsed))
        return *error;
    auto value = std::move(std::get<0>(parsed));
    if (!value.is_object())
        return semantic_error("tool arguments must be an object");
    return value;
}
inline ir::Result<ir::ToolCall> typed_call_result(std::string id, std::string name,
                                                  ir::Json arguments) {
    if (blank(id) || blank(name) || !arguments.is_object())
        return semantic_error("invalid tool call");
    return ir::ToolCall{std::move(id), std::move(name), std::move(arguments)};
}
inline bool present(ir::Json const& value, char const* key) {
    auto it = value.find(key);
    return it != value.end() && !it->is_null();
}
inline ir::Status require_fields_result(ir::Json const& v,
                                        std::initializer_list<std::string_view> supported) {
    if (!v.is_object())
        return semantic_error("expected provider object");
    for (auto it = v.begin(); it != v.end(); ++it) {
        if (std::find(supported.begin(), supported.end(), it.key()) != supported.end())
            continue;
        if (it->is_null() ||
            ((it->is_string() || it->is_array() || it->is_object()) && it->empty()))
            continue;
        return semantic_error("unsupported provider response feature");
    }
    return {};
}
inline ir::Result<std::string> item_identity_result(SemanticDraftCore const& draft,
                                                    ir::Json const& item, std::size_t index) {
    if (!item.is_object())
        return semantic_error("invalid provider item");
    if (auto found = item.find("id"); found != item.end() && !found->is_null()) {
        if (!found->is_string())
            return semantic_error("invalid provider item identity");
        auto id = found->get<std::string>();
        if (!id.empty())
            return id;
    }
    return draft.message_id() + ":" + std::to_string(index);
}
inline ir::Status event_identity_result(http::SseEvent const& frame, std::string const& type) {
    if (!frame.event.empty() && frame.event != "message" && frame.event != type)
        return semantic_error("SSE event identity mismatch");
    return {};
}
inline ir::Result<std::string> required_text(ir::Json const& object, char const* key) {
    if (!object.is_object())
        return semantic_error("expected provider object");
    auto found = object.find(key);
    if (found == object.end() || !found->is_string())
        return semantic_error("missing or invalid provider text field");
    return found->get<std::string>();
}
inline Observation response_observation(ir::Result<ir::ResponseRef> result, ReplayProof proof,
                                        ProviderResponseEvidence evidence = {}) {
    if (auto* error = std::get_if<ir::Error>(&result)) {
        auto failure = ir_protocol_failure(*error);
        failure.evidence = std::move(evidence);
        return failure;
    }
    evidence.usage.reset(); // terminal semantic response owns the exact same usage snapshot
    return Completed{std::move(std::get<0>(result)), proof, std::move(evidence)};
}
inline ir::Result<ir::Json> decode_arguments_result(ir::Json const& wire) {
    if (wire.is_string())
        return parse_arguments_result(wire.get_ref<std::string const&>());
    if (wire.is_object())
        return wire;
    return semantic_error("invalid tool argument representation");
}
inline std::string message_text(ir::MessageView m) {
    std::string out;
    for (auto const& part : m.parts)
        if (auto* text = std::get_if<ir::Text>(&part))
            out += text->text;
    return out;
}
// Partial usage snapshots must merge by field rather than treating a missing
// counter as zero. The shape assigns the accounting convention and exact wire
// names; there is no provider switch in this accumulator.
class StreamUsageCore {
    struct Field {
        std::optional<std::int64_t> value;
        std::string wire;
    };
    Field input_, output_, cached_, write_, reasoning_;
    std::optional<double> cost_;
    std::string cost_wire_;
    bool exclusive_;
    static ir::Status read(Field& f, ir::Json const& object, char const* key,
                           std::string path = {}) {
        if (!object.is_object())
            return semantic_error("expected usage object");
        auto it = object.find(key);
        if (it == object.end() || it->is_null())
            return {};
        auto result = counter_value(lease::access::make_ro(static_cast<ir::Json const&>(*it)));
        if (auto* error = std::get_if<ir::Error>(&result))
            return *error;
        f.value = std::get<0>(result);
        f.wire = path.empty() ? key : std::move(path);
        return {};
    }

  public:
    explicit StreamUsageCore(bool exclusive) : exclusive_(exclusive) {}
    ir::Status input_result(ir::Json const& v, char const* key) {
        return read(input_, v, key);
    }
    ir::Status output_result(ir::Json const& v, char const* key) {
        return read(output_, v, key);
    }
    ir::Status cached_result(ir::Json const& v, char const* key, std::string path = {}) {
        return read(cached_, v, key, std::move(path));
    }
    ir::Status write_result(ir::Json const& v, char const* key, std::string path = {}) {
        return read(write_, v, key, std::move(path));
    }
    ir::Status reasoning_result(ir::Json const& v, char const* key, std::string path = {}) {
        return read(reasoning_, v, key, std::move(path));
    }
    ir::Status cost_result(ir::Json const& v, char const* key) {
        auto it = v.find(key);
        if (it == v.end() || it->is_null())
            return {};
        if (!it->is_number())
            return semantic_error("invalid provider cost");
        auto value = it->get<double>();
        if (!std::isfinite(value) || value < 0)
            return semantic_error("invalid provider cost");
        cost_ = value;
        cost_wire_ = key;
        return {};
    }
    ir::Result<ir::Usage> finish_result() const {
        ir::Usage u;
        auto apply = [&](Field const& f, std::int64_t& value, char const* name) {
            if (!f.value)
                return;
            value = *f.value;
            u.reported_fields.emplace_back(name);
            u.raw_counters.push_back({f.wire, *f.value});
        };
        apply(input_, u.input_tokens, "input_tokens");
        apply(output_, u.output_tokens, "output_tokens");
        apply(cached_, u.cached_input_tokens, "cached_input_tokens");
        apply(write_, u.cache_write_input_tokens, "cache_write_input_tokens");
        apply(reasoning_, u.reasoning_tokens, "reasoning_tokens");
        if (cost_) {
            u.cost = *cost_;
            u.reported_fields.emplace_back("cost");
            u.raw_counters.push_back({cost_wire_, *cost_});
        }
        u.reasoning_tokens_reported = reasoning_.value.has_value();
        u.raw_input_tokens = input_.value;
        u.reported = !u.reported_fields.empty();
        u.final = u.reported;
        if (!u.reported)
            return u;
        u.input_accounting = exclusive_ ? "exclusive_cache" : "inclusive_cache";
        auto limit = std::numeric_limits<std::int64_t>::max();
        if (u.cache_write_input_tokens > limit - u.cached_input_tokens)
            return semantic_error("usage cache overflow");
        auto cached = u.cached_input_tokens + u.cache_write_input_tokens;
        if (input_.value) {
            if (exclusive_) {
                if (u.input_tokens > limit - cached)
                    return semantic_error("usage input overflow");
                u.uncached_input_tokens = u.input_tokens;
                u.input_tokens += cached;
            } else {
                if (cached > u.input_tokens)
                    return semantic_error("cache counters exceed total input");
                u.uncached_input_tokens = u.input_tokens - cached;
            }
        }
        return u;
    }
};

}
