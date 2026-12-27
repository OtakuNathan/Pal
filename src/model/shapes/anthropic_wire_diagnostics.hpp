#pragma once
#include "pal_native/drain.hpp"
#include "../../include/pal_native/json_write.hpp"
#include <utility>
#include "../../include/pal_native/transfer.hpp"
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
            auto sealed = ir::NativeValues::seal_wire_units(std::exchange(pending, {}));
            if (auto* error = std::get_if<ir::Error>(&sealed))
                return request_ir_failure(error->kind, std::string(error->diagnostic));
            slices.push_back({std::get<0>(transfer::move(sealed)), 0, n, false});
            pending.clear();
            return {};
        }
        ShapeStatus append(Units tail) {
            if (tail.size > std::numeric_limits<std::uint64_t>::max() - size)
                return invalid_shape_request("Anthropic diagnostic unit extent");
            if (!tail.slices.empty()) {
                if (auto error = freeze())
                    return error;
                for (auto item : transfer::Drain{std::exchange(tail.slices, {})})
                    slices.push_back(transfer::move(item));
            }
            for (auto item : transfer::Drain{std::exchange(tail.pending, {})})
                pending.push_back(transfer::move(item));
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
        for (auto g = groups_.begin(); g != groups_.end(); ++g)
            if (!g->begin())
                return cache_digest_refused();
        return {};
    }
    ShapeStatus commit_target() {
        if (!target_)
            return {};
        auto value = *std::exchange(target_, std::nullopt);
        auto const* committed =
            value.claims == value.original ? &value.original_groups : &value.mixed_groups;
        for (std::size_t i = 0; i < groups_.size(); ++i)
            groups_[i].restore(&(*committed)[i]);
        if (auto error = units_.push(value.claims, value.digest))
            return error;
        return units_.append(transfer::move(value).trailing);
    }
    ShapeStatus append(ir::Json const* raw, Component region, bool cacheable) {
        return append_encoded(diagnostic_json(raw), region, cacheable);
    }
    ShapeStatus append_encoded(ShapeResult<std::string> encoded, Component region, bool cacheable) {
        if (std::holds_alternative<Failure>(encoded))
            return std::get<Failure>(transfer::move(encoded));
        auto const* bytes = &std::get<0>(encoded);
        auto digest = diagnostic_digest(*bytes);
        if (std::holds_alternative<Failure>(digest))
            return std::get<Failure>(transfer::move(digest));
        auto value = std::get<0>(digest);
        if (cacheable) {
            if (auto error = commit_target())
                return error;
            Target next{value, region, region, groups_, groups_, {}};
            if (!next.original_groups[index(region)].append(*bytes) ||
                !next.mixed_groups[index(Component::unknown)].append(*bytes))
                return cache_digest_refused();
            target_.emplace(transfer::move(next));
            return {};
        }
        if (target_) {
            if (!target_->original_groups[index(region)].append(*bytes) ||
                !target_->mixed_groups[index(region)].append(*bytes))
                return cache_digest_refused();
            return target_->trailing.push(region, value);
        }
        if (!groups_[index(region)].append(*bytes))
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
        if (!guidance_.empty()) {
            ir::Json guidance = {{"type", "text"}, {"text", guidance_}};
            return append_encoded(DiagnosticValue{transfer::move(guidance)}.encode(),
                                  Component::history, false);
        }
        return {};
    }

  public:
    explicit WireDiagnostics(std::string guidance) : guidance_(transfer::move(guidance)) {}
    ShapeStatus system(ir::Json const* block, ir::Region owner) {
        if (chronological_)
            return invalid_shape_request("Anthropic diagnostic system after body");
        if (auto error = begin())
            return error;
        return append(block, diagnostic_region(owner), false);
    }
    ShapeStatus row(ir::Json const* raw, ir::Region owner) {
        if (auto error = enter_body())
            return error;
        if (auto error = commit_target())
            return error;
        auto content = raw->find("content");
        if (content == raw->end() || !content->is_array())
            return invalid_shape_request("Anthropic diagnostic row shape");
        row_.emplace(diagnostic_region(owner));
        scoped_ = raw->contains("clear_at") && raw->at("clear_at") == "next_user_message";
        ir::Json envelope = ir::Json::object();
        for (auto it = raw->begin(); it != raw->end(); ++it)
            if (it.key() != "content")
                wire_json::put(&envelope, it.key(), *it);
        if (auto error =
                append_encoded(DiagnosticValue{transfer::move(envelope)}.encode(), *row_, false))
            return error;
        return blocks(&*content);
    }
    ShapeStatus blocks(ir::Json const* values) {
        if (!row_ || !values->is_array())
            return invalid_shape_request("Anthropic diagnostic merge row");
        for (auto block = (*values).cbegin(); block != (*values).cend(); ++block)
            if (auto error = append(&*block, *row_, !scoped_ && cacheable_block(&*block)))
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
    ShapeResult<ir::WireDescriptionRef> finish(ir::Json const* body) {
        if (auto error = enter_body())
            return *transfer::move(error);
        if (!row_) {
            ir::Json row = {{"role", "user"}, {"content", "Continue."}};
            if (auto error = append_encoded(DiagnosticValue{transfer::move(row)}.encode(),
                                            Component::history, false))
                return *transfer::move(error);
        }
        if (auto error = commit_target())
            return *transfer::move(error);
        if (auto error = units_.freeze())
            return *transfer::move(error);
        // Portable Anthropic parameters follow tools/tool_choice, then thinking.
        ir::Json params = ir::Json::object();
        for (auto key : {"model", "tool_choice", "output_config", "thinking"})
            if (body->contains(key))
                wire_json::put(&params, key, body->at(key));
        return seal_diagnostic_groups(groups_, body, transfer::move(params),
                                      std::exchange(units_.slices, {}), units_.size,
                                      units_.non_dynamic);
    }
};
}
