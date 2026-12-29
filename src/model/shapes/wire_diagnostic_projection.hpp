#pragma once
#include "pal_native/interop/octets/character.hpp"
#include "../../include/pal_native/json_write.hpp"
#include <utility>
#include "../../include/pal_native/transfer.hpp"
#include "marker_digest.hpp"
#include "pal_native/wire_diagnostics.hpp"

namespace pal::native_v1::model::shapes {
// Ordered compact Python-equivalent JSON for the existing diagnostic byte
// contract. This never canonicalizes provider object key order.
inline FloatEncoding append_ordered_diagnostic_json(ir::Json const* value, std::string* out) {
    if (value->is_number_float())
        return append_python_float(value->get<double>(), out);
    if (value->is_object()) {
        *out += '{';
        bool first = true;
        for (auto it = value->begin(); it != value->end(); ++it) {
            if (!first)
                *out += ',';
            first = false;
            *out += ir::Json(it.key()).dump();
            *out += ':';
            if (auto error = append_ordered_diagnostic_json(&*it, out); error != FloatEncoding::ok)
                return error;
        }
        *out += '}';
    } else if (value->is_array()) {
        *out += '[';
        bool first = true;
        for (auto item = (*value).cbegin(); item != (*value).cend(); ++item) {
            if (!first)
                *out += ',';
            first = false;
            if (auto error = append_ordered_diagnostic_json(&*item, out);
                error != FloatEncoding::ok)
                return error;
        }
        *out += ']';
    } else
        *out += value->dump();
    return {};
}
inline ShapeResult<std::string> diagnostic_json(ir::Json const* value) {
    if (auto error = validate_wire_json(value))
        return request_ir_failure(error->kind, std::string(error->diagnostic));
    std::string bytes;
    if (auto error = append_ordered_diagnostic_json(value, &bytes); error != FloatEncoding::ok)
        return float_refusal(error);
    return bytes;
}
inline ShapeResult<ir::WireDigest> diagnostic_digest(std::string_view bytes) {
    ir::WireDigest digest;
    digest.bytes = bytes.size();
    if (!SHA256(interop::octets(bytes.data()), bytes.size(), digest.hash.data()))
        return cache_digest_refused();
    return digest;
}
// Small, generated diagnostic fragments own their JSON until encoding
// completes. Existing provider subtrees still use diagnostic_json directly.
struct DiagnosticValue {
    ir::Json value;
    ShapeResult<std::string> encode() const {
        return diagnostic_json(&value);
    }
    ShapeResult<ir::WireDigest> digest() const {
        auto encoded = encode();
        if (std::holds_alternative<Failure>(encoded))
            return std::get<Failure>(transfer::move(encoded));
        return diagnostic_digest(std::get<0>(encoded));
    }
};
inline ir::WireComponent diagnostic_region(ir::Region region) noexcept {
    if (region == ir::Region::stable_system)
        return ir::WireComponent::stable;
    if (region == ir::Region::active_dynamic)
        return ir::WireComponent::dynamic;
    return ir::WireComponent::history;
}
struct DiagnosticGroup {
    CacheDigest digest;
    std::uint64_t bytes = 0, count = 0;
    bool fragment(std::string_view value) noexcept {
        if (value.size() > std::numeric_limits<std::uint64_t>::max() - bytes ||
            !digest.append(value))
            return false;
        bytes += value.size();
        return true;
    }
    bool start_value() noexcept {
        if (count == std::numeric_limits<std::uint64_t>::max() || (count && !fragment(",")))
            return false;
        ++count;
        return true;
    }
    bool append(std::string_view value) noexcept {
        return start_value() && fragment(value);
    }
    bool begin() noexcept {
        bytes = 1;
        count = 0;

        return digest.initialize() && digest.append("[");
    }
    void restore(DiagnosticGroup const* source) noexcept {
        digest.restore(&source->digest);
        bytes = source->bytes;
        count = source->count;
    }
    bool finish(ir::WireDigest* result) const noexcept {
        auto state = digest;
        if (bytes == std::numeric_limits<std::uint64_t>::max() || !state.append("]") ||
            !state.finish(result->hash.data()))
            return false;
        result->bytes = bytes + 1;
        return true;
    }
};
// Each shape chooses parameter order; the digest layout and publication
// protocol are identical for Responses, Chat and Messages.
inline ShapeResult<ir::WireDescriptionRef>
seal_diagnostic_groups(std::span<DiagnosticGroup const> groups, ir::Json const* body,
                       ir::Json parameters, std::vector<ir::WireUnitSlice> slices,
                       std::uint64_t count, std::uint64_t non_dynamic) {
    constexpr auto tools = static_cast<std::size_t>(ir::WireComponent::tools);
    if (groups.size() != tools)
        return invalid_shape_request("wire diagnostic group count");
    auto tool_digest =
        DiagnosticValue{
            ir::Json::array({body->contains("tools") ? body->at("tools") : ir::Json::array()})}
            .digest();
    if (std::holds_alternative<Failure>(tool_digest))
        return std::get<Failure>(transfer::move(tool_digest));
    auto params = DiagnosticValue{transfer::move(parameters)}.digest();
    if (std::holds_alternative<Failure>(params))
        return std::get<Failure>(transfer::move(params));
    ir::WireDescriptionData data{
        transfer::move(slices), {}, std::get<0>(params).hash, count, non_dynamic};
    for (std::size_t i = 0; i < tools; ++i)
        if (!groups[i].finish(&data.components[i]))
            return cache_digest_refused();
    auto* output = &data.components[tools];
    auto const* tool = &std::get<0>(tool_digest);
    output->bytes = tool->bytes;
    std::ranges::copy(tool->hash, output->hash.begin());
    auto sealed = ir::NativeValues::seal_wire_description(transfer::move(data));
    if (auto* error = std::get_if<ir::Error>(&sealed))
        return request_ir_failure(error->kind, std::string(error->diagnostic));
    return std::get<0>(transfer::move(sealed));
}
class WireDiagnosticProjection {
    using Component = ir::WireComponent;
    static constexpr std::size_t region_count = static_cast<std::size_t>(Component::tools);
    static constexpr std::size_t index(Component c) noexcept {
        return static_cast<std::size_t>(c);
    }
    using Group = DiagnosticGroup;
    struct Snapshot {
        std::array<Group, region_count> groups;
        Group all;
        std::uint64_t items = 0, units = 0, non_dynamic = 0;
        bool begin() noexcept {
            if (!all.begin())
                return false;
            for (auto g = groups.begin(); g != groups.end(); ++g)
                if (!g->begin())
                    return false;
            return true;
        }
        bool invalidate() noexcept {
            for (std::size_t i = 0; i < groups.size(); ++i)
                if (i != index(Component::history) && !groups[i].begin())
                    return false;
            groups[index(Component::history)].restore(&all);
            non_dynamic = units;
            return true;
        }
    } state_;
    struct Checkpoint {
        Snapshot before;
        Component region;
    };
    std::vector<Checkpoint> rollback_;
    std::vector<ir::WireUnitSlice> slices_;
    std::vector<ir::WireUnit> pending_;
    ShapeStatus append_unit(ir::Json const* value, Component region) {
        return append_encoded(diagnostic_json(value), region);
    }
    ShapeStatus append_encoded(ShapeResult<std::string> serialized, Component region) {
        if (std::holds_alternative<Failure>(serialized))
            return std::get<Failure>(transfer::move(serialized));
        auto const* bytes = &std::get<0>(serialized);
        auto digest = diagnostic_digest(*bytes);
        if (std::holds_alternative<Failure>(digest))
            return std::get<Failure>(transfer::move(digest));
        if (state_.units == std::numeric_limits<std::uint64_t>::max() ||
            !state_.all.append(*bytes) || !state_.groups[index(region)].append(*bytes))
            return cache_digest_refused();
        pending_.push_back({region, std::get<0>(transfer::move(digest))});
        ++state_.units;
        state_.non_dynamic += region != Component::dynamic;
        return {};
    }

  public:
    ShapeStatus begin() noexcept {
        return state_.begin() ? ShapeStatus{} : ShapeStatus(cache_digest_refused());
    }
    std::uint64_t items() const noexcept {
        return state_.items;
    }
    void barrier() noexcept {
        rollback_.clear();
    }
    ShapeStatus append(ir::Json const* item, Component region, bool removable) {
        if (region >= Component::tools || state_.items == std::numeric_limits<std::uint64_t>::max())
            return invalid_shape_request("wire diagnostic item extent");
        if (removable)
            rollback_.push_back({state_, region});
        else
            barrier();
        if (auto content = item->find("content"); content != item->end() && content->is_array()) {
            ir::Json envelope = ir::Json::object();
            for (auto it = item->begin(); it != item->end(); ++it)
                if (it.key() != "content")
                    wire_json::put(&envelope, it.key(), *it);
            if (auto error =
                    append_encoded(DiagnosticValue{transfer::move(envelope)}.encode(), region))
                return error;
            for (auto block = (*content).cbegin(); block != (*content).cend(); ++block)
                if (auto error = append_unit(&*block, region))
                    return error;
        } else if (auto error = append_unit(item, region))
            return error;
        ++state_.items;
        return {};
    }
    ShapeResult<std::vector<Component>> discard(std::size_t count) {
        if (count > rollback_.size())
            return invalid_shape_request("wire diagnostic rollback extent");
        if (!count)
            return std::vector<Component>{};
        auto first = rollback_.size() - count;
        auto target = rollback_[first].before.units;
        if (target > state_.units || pending_.size() > state_.units)
            return invalid_shape_request("wire diagnostic rollback invariant");
        std::vector<Component> owners;
        owners.reserve(count);
        for (auto it = rollback_.begin() + static_cast<std::ptrdiff_t>(first);
             it != rollback_.end(); ++it)
            owners.push_back(it->region);
        auto sealed = state_.units - pending_.size();
        if (target >= sealed)
            pending_.resize(static_cast<std::size_t>(target - sealed));
        else {
            pending_.clear();
            auto remove = sealed - target;
            while (remove && !slices_.empty()) {
                auto* slice = &slices_.back();
                if (remove >= slice->size()) {
                    remove -= slice->size();
                    slices_.pop_back();
                } else {
                    slice->end -= static_cast<std::size_t>(remove);
                    remove = 0;
                }
            }
            if (remove)
                return invalid_shape_request("wire diagnostic missing rollback units");
        }
        auto const* checkpoint = &rollback_[first].before;
        state_.items = checkpoint->items;
        state_.units = checkpoint->units;
        state_.non_dynamic = checkpoint->non_dynamic;
        state_.all.restore(&checkpoint->all);
        for (std::size_t i = 0; i < region_count; ++i)
            state_.groups[i].restore(&checkpoint->groups[i]);
        rollback_.resize(first);
        return owners;
    }
    ShapeStatus invalidate_prior() {
        if (!state_.invalidate())
            return cache_digest_refused();
        for (auto slice = slices_.begin(); slice != slices_.end(); ++slice)
            slice->history_override = true;
        for (auto unit = pending_.begin(); unit != pending_.end(); ++unit)
            unit->region = Component::history;
        for (auto point = rollback_.begin(); point != rollback_.end(); ++point) {
            point->region = Component::history;
            if (!point->before.invalidate())
                return cache_digest_refused();
        }
        return {};
    }
    ShapeStatus freeze() {
        if (pending_.empty())
            return {};
        auto count = pending_.size();
        auto value = ir::NativeValues::seal_wire_units(std::exchange(pending_, {}));
        if (auto* error = std::get_if<ir::Error>(&value))
            return request_ir_failure(error->kind, std::string(error->diagnostic));
        slices_.push_back({std::get<0>(transfer::move(value)), 0, count, false});
        pending_.clear();
        return {};
    }
    ShapeResult<ir::WireDescriptionRef> finish(ir::Json const* body, std::size_t frozen,
                                               bool suffix, bool placeholder) {
        if (placeholder) {
            if (body->at("input").size() != 1 || frozen)
                return invalid_shape_request("wire diagnostic placeholder extent");
            if (auto error = append(&body->at("input").front(), Component::history, false))
                return *transfer::move(error);
        }
        if (frozen > std::numeric_limits<std::uint64_t>::max() - body->at("input").size() ||
            items() != frozen + body->at("input").size())
            return invalid_shape_request("wire diagnostic item count changed");
        if (auto error = freeze())
            return *transfer::move(error);
        if (suffix && body->contains("instructions") && !body->at("instructions").empty()) {
            auto encoded = diagnostic_json(&body->at("instructions"));
            if (std::holds_alternative<Failure>(encoded))
                return std::get<Failure>(transfer::move(encoded));
            if (!state_.groups[index(Component::dynamic)].append(std::get<0>(encoded)))
                return cache_digest_refused();
        }
        // The portable codec's raw parameter ordering is part of its diagnostic
        // hash contract; the transport may place reasoning before tool_choice.
        ir::Json parameters = ir::Json::object();
        for (auto key : {"model", "instructions", "store", "include", "tool_choice", "reasoning"})
            if (body->contains(key) && !(suffix && std::string_view(key) == "instructions"))
                wire_json::put(&parameters, key, body->at(key));
        return seal_diagnostic_groups(state_.groups, body, transfer::move(parameters),
                                      std::exchange(slices_, {}), state_.units, state_.non_dynamic);
    }
};
}
