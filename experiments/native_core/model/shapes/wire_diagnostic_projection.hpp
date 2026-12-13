#pragma once
#include "marker_digest.hpp"
#include "pal_native/wire_diagnostics.hpp"

namespace pal::native_v1::model::shapes {
// Ordered compact Python-equivalent JSON for the existing diagnostic byte
// contract. This never canonicalizes provider object key order.
inline ShapeStatus append_ordered_diagnostic_json(ir::Json const& value, std::string& out) {
    if (value.is_number_float())
        return append_python_float(value.get<double>(), out);
    if (value.is_object()) {
        out += '{';
        bool first = true;
        for (auto it = value.begin(); it != value.end(); ++it) {
            if (!first)
                out += ',';
            first = false;
            out += ir::Json(it.key()).dump();
            out += ':';
            if (auto error = append_ordered_diagnostic_json(*it, out))
                return error;
        }
        out += '}';
    } else if (value.is_array()) {
        out += '[';
        bool first = true;
        for (auto const& item : value) {
            if (!first)
                out += ',';
            first = false;
            if (auto error = append_ordered_diagnostic_json(item, out))
                return error;
        }
        out += ']';
    } else
        out += value.dump();
    return {};
}
inline ShapeResult<std::string> diagnostic_json(ir::Json const& value) {
    if (auto error = validate_wire_json(value))
        return request_ir_failure(*error);
    std::string bytes;
    if (auto error = append_ordered_diagnostic_json(value, bytes))
        return std::move(*error);
    return bytes;
}
inline ShapeResult<ir::WireDigest> diagnostic_digest(std::string_view bytes) {
    ir::WireDigest digest;
    digest.bytes = bytes.size();
    if (!SHA256(reinterpret_cast<unsigned char const*>(bytes.data()), bytes.size(),
                digest.hash.data()))
        return cache_digest_refused();
    return digest;
}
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
        digest = CacheDigest{};
        return digest.initialize() && digest.append("[");
    }
    ShapeResult<ir::WireDigest> finish() const {
        auto state = digest;
        if (bytes == std::numeric_limits<std::uint64_t>::max() || !state.append("]"))
            return cache_digest_refused();
        ir::WireDigest result;
        result.bytes = bytes + 1;
        if (SHA256_Final(result.hash.data(), &state.state) != 1)
            return cache_digest_refused();
        return result;
    }
};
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
            return all.begin() && std::all_of(groups.begin(), groups.end(),
                                              [](auto& group) { return group.begin(); });
        }
        bool invalidate() noexcept {
            for (std::size_t i = 0; i < groups.size(); ++i)
                if (i != index(Component::history) && !groups[i].begin())
                    return false;
            groups[index(Component::history)] = all;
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
    ShapeStatus append_unit(ir::Json const& value, Component region) {
        auto serialized = diagnostic_json(value);
        if (auto* error = std::get_if<Failure>(&serialized))
            return std::move(*error);
        auto const& bytes = std::get<0>(serialized);
        auto digest = diagnostic_digest(bytes);
        if (auto* error = std::get_if<Failure>(&digest))
            return std::move(*error);
        if (state_.units == std::numeric_limits<std::uint64_t>::max() ||
            !state_.all.append(bytes) || !state_.groups[index(region)].append(bytes))
            return cache_digest_refused();
        pending_.push_back({region, std::move(std::get<0>(digest))});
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
    ShapeStatus append(ir::Json const& item, Component region, bool removable) {
        if (region >= Component::tools || state_.items == std::numeric_limits<std::uint64_t>::max())
            return invalid_shape_request("wire diagnostic item extent");
        if (removable)
            rollback_.push_back({state_, region});
        else
            barrier();
        if (auto content = item.find("content"); content != item.end() && content->is_array()) {
            ir::Json envelope = ir::Json::object();
            for (auto it = item.begin(); it != item.end(); ++it)
                if (it.key() != "content")
                    envelope[it.key()] = *it;
            if (auto error = append_unit(envelope, region))
                return error;
            for (auto const& block : *content)
                if (auto error = append_unit(block, region))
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
                auto& slice = slices_.back();
                if (remove >= slice.size()) {
                    remove -= slice.size();
                    slices_.pop_back();
                } else {
                    slice.end -= static_cast<std::size_t>(remove);
                    remove = 0;
                }
            }
            if (remove)
                return invalid_shape_request("wire diagnostic missing rollback units");
        }
        state_ = rollback_[first].before;
        rollback_.resize(first);
        return owners;
    }
    ShapeStatus invalidate_prior() {
        if (!state_.invalidate())
            return cache_digest_refused();
        for (auto& slice : slices_)
            slice.history_override = true;
        for (auto& unit : pending_)
            unit.region = Component::history;
        for (auto& point : rollback_) {
            point.region = Component::history;
            if (!point.before.invalidate())
                return cache_digest_refused();
        }
        return {};
    }
    ShapeStatus freeze() {
        if (pending_.empty())
            return {};
        auto count = pending_.size();
        auto value = ir::NativeValues::seal_wire_units(std::move(pending_));
        if (auto* error = std::get_if<ir::Error>(&value))
            return request_ir_failure(*error);
        slices_.push_back({std::move(std::get<0>(value)), 0, count, false});
        pending_.clear();
        return {};
    }
    ShapeResult<ir::WireDescriptionRef> finish(ir::Json const& body, std::size_t frozen,
                                               bool suffix, bool placeholder) {
        if (placeholder) {
            if (body.at("input").size() != 1 || frozen)
                return invalid_shape_request("wire diagnostic placeholder extent");
            if (auto error = append(body.at("input").front(), Component::history, false))
                return std::move(*error);
        }
        if (frozen > std::numeric_limits<std::uint64_t>::max() - body.at("input").size() ||
            items() != frozen + body.at("input").size())
            return invalid_shape_request("wire diagnostic item count changed");
        if (auto error = freeze())
            return std::move(*error);
        if (suffix && body.contains("instructions") && !body.at("instructions").empty()) {
            auto encoded = diagnostic_json(body.at("instructions"));
            if (auto* error = std::get_if<Failure>(&encoded))
                return std::move(*error);
            if (!state_.groups[index(Component::dynamic)].append(std::get<0>(encoded)))
                return cache_digest_refused();
        }
        ir::WireDescriptionData data;
        data.count = state_.units;
        data.non_dynamic = state_.non_dynamic;
        data.slices = std::move(slices_);
        for (std::size_t i = 0; i < region_count; ++i) {
            auto digest = state_.groups[i].finish();
            if (auto* error = std::get_if<Failure>(&digest))
                return std::move(*error);
            data.components[i] = std::get<0>(digest);
        }
        auto tools = diagnostic_json(
            ir::Json::array({body.contains("tools") ? body.at("tools") : ir::Json::array()}));
        if (auto* error = std::get_if<Failure>(&tools))
            return std::move(*error);
        auto tool_digest = diagnostic_digest(std::get<0>(tools));
        if (auto* error = std::get_if<Failure>(&tool_digest))
            return std::move(*error);
        data.components[index(Component::tools)] = std::get<0>(tool_digest);
        // The portable codec's raw parameter ordering is part of its diagnostic
        // hash contract; the transport may place reasoning before tool_choice.
        ir::Json parameters = ir::Json::object();
        for (auto key : {"model", "instructions", "store", "include", "tool_choice", "reasoning"})
            if (body.contains(key) && !(suffix && std::string_view(key) == "instructions"))
                parameters[key] = body.at(key);
        auto raw = diagnostic_json(parameters);
        if (auto* error = std::get_if<Failure>(&raw))
            return std::move(*error);
        auto digest = diagnostic_digest(std::get<0>(raw));
        if (auto* error = std::get_if<Failure>(&digest))
            return std::move(*error);
        data.parameters = std::get<0>(digest).hash;
        auto sealed = ir::NativeValues::seal_wire_description(std::move(data));
        if (auto* error = std::get_if<ir::Error>(&sealed))
            return request_ir_failure(*error);
        return std::move(std::get<0>(sealed));
    }
};
}
