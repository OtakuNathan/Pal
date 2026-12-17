#pragma once
#include "anthropic_span_audit.hpp"
#include "wire_diagnostic_projection.hpp"

namespace pal::native_v1::model::shapes::anthropic_cache {

// Exact raw ordered units, independent of the canonical economic SHA and
// marked upload. In a merged array row the first author owns every block;
// later spans claim only the last cacheable block. That last target may
// precede arbitrarily many non-cacheable blocks, so keep two rolling group
// branches (original attribution vs mixed) until a new target closes it.
class WireDiagnostics {
    using Component = ir::WireComponent;
    static constexpr auto count = static_cast<std::size_t>(Component::tools);
    using Groups = std::array<DiagnosticGroup, count>;
    static constexpr std::size_t index(Component region) noexcept {
        return static_cast<std::size_t>(region);
    }
    struct Units {
        std::vector<ir::WireUnitSlice> slices;
        std::vector<ir::WireUnit> pending;
        std::uint64_t size = 0, non_dynamic = 0;
        ShapeStatus push(Component region, ir::WireDigest digest) {
            if (size == std::numeric_limits<std::uint64_t>::max())
                return invalid_shape_request("Anthropic diagnostic unit extent");
            pending.push_back({region, digest});
            ++size;
            non_dynamic += region != Component::dynamic;
            return {};
        }
        ShapeStatus freeze() {
            if (pending.empty())
                return {};
            auto n = pending.size();
            auto sealed = ir::NativeValues::seal_wire_units(std::move(pending));
            if (auto* error = std::get_if<ir::Error>(&sealed))
                return request_ir_failure(*error);
            slices.push_back({std::move(std::get<0>(sealed)), 0, n, false});
            pending.clear();
            return {};
        }
        ShapeStatus append(Units&& tail) {
            if (tail.size > std::numeric_limits<std::uint64_t>::max() - size)
                return invalid_shape_request("Anthropic diagnostic unit extent");
            if (!tail.slices.empty()) {
                if (auto error = freeze())
                    return error;
                slices.insert(slices.end(), std::make_move_iterator(tail.slices.begin()),
                              std::make_move_iterator(tail.slices.end()));
            }
            pending.insert(pending.end(), std::make_move_iterator(tail.pending.begin()),
                           std::make_move_iterator(tail.pending.end()));
            size += tail.size;
            non_dynamic += tail.non_dynamic;
            return {};
        }
    };
    struct Target {
        ir::WireDigest digest;
        Component original, claims;
        Groups original_groups, mixed_groups;
        Units trailing;
    };
    Groups groups_;
    Units units_;
    std::optional<Target> target_;
    std::optional<Component> row_;
    bool begun_ = false, chronological_ = false, scoped_ = false;
    std::string guidance_;
    ShapeStatus begin() {
        if (begun_)
            return {};
        begun_ = true;
        return std::all_of(groups_.begin(), groups_.end(),
                           [](auto& group) { return group.begin(); })
                   ? ShapeStatus{}
                   : ShapeStatus(cache_digest_refused());
    }
    ShapeStatus commit_target() {
        if (!target_)
            return {};
        auto value = std::move(*target_);
        target_.reset();
        groups_ = value.claims == value.original ? value.original_groups : value.mixed_groups;
        if (auto error = units_.push(value.claims, value.digest))
            return error;
        return units_.append(std::move(value.trailing));
    }
    ShapeStatus append(ir::Json const& raw, Component region, bool cacheable) {
        auto encoded = diagnostic_json(raw);
        if (auto* error = std::get_if<Failure>(&encoded))
            return std::move(*error);
        auto const& bytes = std::get<0>(encoded);
        auto digest = diagnostic_digest(bytes);
        if (auto* error = std::get_if<Failure>(&digest))
            return std::move(*error);
        auto value = std::get<0>(digest);
        if (cacheable) {
            if (auto error = commit_target())
                return error;
            Target next{value, region, region, groups_, groups_, {}};
            if (!next.original_groups[index(region)].append(bytes) ||
                !next.mixed_groups[index(Component::unknown)].append(bytes))
                return cache_digest_refused();
            target_.emplace(std::move(next));
            return {};
        }
        if (target_) {
            if (!target_->original_groups[index(region)].append(bytes) ||
                !target_->mixed_groups[index(region)].append(bytes))
                return cache_digest_refused();
            return target_->trailing.push(region, value);
        }
        if (!groups_[index(region)].append(bytes))
            return cache_digest_refused();
        return units_.push(region, value);
    }
    ShapeStatus enter_body() {
        if (auto error = begin())
            return error;
        if (chronological_)
            return {};
        chronological_ = true;
        // Root guidance has no semantic span claim in the portable codec.
        if (!guidance_.empty())
            return append(ir::Json{{"type", "text"}, {"text", guidance_}}, Component::history,
                          false);
        return {};
    }

  public:
    explicit WireDiagnostics(std::string guidance) : guidance_(std::move(guidance)) {}
    ShapeStatus system(ir::Json const& block, ir::Region owner) {
        if (chronological_)
            return invalid_shape_request("Anthropic diagnostic system after body");
        if (auto error = begin())
            return error;
        return append(block, diagnostic_region(owner), false);
    }
    ShapeStatus row(ir::Json const& raw, ir::Region owner) {
        if (auto error = enter_body())
            return error;
        if (auto error = commit_target())
            return error;
        auto content = raw.find("content");
        if (content == raw.end() || !content->is_array())
            return invalid_shape_request("Anthropic diagnostic row shape");
        row_ = diagnostic_region(owner);
        scoped_ = raw.contains("clear_at") && raw.at("clear_at") == "next_user_message";
        ir::Json envelope = ir::Json::object();
        for (auto it = raw.begin(); it != raw.end(); ++it)
            if (it.key() != "content")
                envelope[it.key()] = *it;
        if (auto error = append(envelope, *row_, false))
            return error;
        return blocks(*content);
    }
    ShapeStatus blocks(ir::Json const& values) {
        if (!row_ || !values.is_array())
            return invalid_shape_request("Anthropic diagnostic merge row");
        for (auto const& block : values)
            if (auto error = append(block, *row_, !scoped_ && cacheable_block(block)))
                return error;
        return {};
    }
    void claim(ir::Region owner) noexcept {
        // Later spans claim the current last target, not every appended block.
        if (target_ && target_->claims != diagnostic_region(owner))
            target_->claims = Component::unknown;
    }
    ShapeStatus freeze() {
        if (auto error = units_.freeze())
            return error;
        if (target_)
            return target_->trailing.freeze();
        return {};
    }
    ShapeResult<ir::WireDescriptionRef> finish(ir::Json const& body) {
        if (auto error = enter_body())
            return std::move(*error);
        if (!row_)
            if (auto error = append(ir::Json{{"role", "user"}, {"content", "Continue."}},
                                    Component::history, false))
                return std::move(*error);
        if (auto error = commit_target())
            return std::move(*error);
        if (auto error = units_.freeze())
            return std::move(*error);
        ir::WireDescriptionData data;
        data.count = units_.size;
        data.non_dynamic = units_.non_dynamic;
        data.slices = std::move(units_.slices);
        for (std::size_t i = 0; i < count; ++i) {
            auto value = groups_[i].finish();
            if (auto* error = std::get_if<Failure>(&value))
                return std::move(*error);
            data.components[i] = std::get<0>(value);
        }
        auto tools = diagnostic_json(
            ir::Json::array({body.contains("tools") ? body.at("tools") : ir::Json::array()}));
        if (auto* error = std::get_if<Failure>(&tools))
            return std::move(*error);
        auto tool_digest = diagnostic_digest(std::get<0>(tools));
        if (auto* error = std::get_if<Failure>(&tool_digest))
            return std::move(*error);
        data.components[index(Component::tools)] = std::get<0>(tool_digest);
        // Portable Anthropic parameters follow tools/tool_choice, then thinking.
        ir::Json params = ir::Json::object();
        for (auto key : {"model", "tool_choice", "output_config", "thinking"})
            if (body.contains(key))
                params[key] = body.at(key);
        auto bytes = diagnostic_json(params);
        if (auto* error = std::get_if<Failure>(&bytes))
            return std::move(*error);
        auto digest = diagnostic_digest(std::get<0>(bytes));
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
