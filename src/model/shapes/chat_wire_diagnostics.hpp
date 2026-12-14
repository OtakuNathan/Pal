#pragma once
#include "wire_diagnostic_projection.hpp"
#include "chat_marker_projection.hpp"

namespace pal::native_v1::model::shapes {

// Raw Chat diagnostics follow the portable codec's ordered JSON units, not
// the normalized marker wire. A first semantic message owns the complete
// array-row envelope and all its blocks; later authors claim only appended
// blocks. A merged string row has one indivisible unit with unioned claims.
class ChatWireDiagnostics {
    using Component = ir::WireComponent;
    static constexpr std::size_t region_count = static_cast<std::size_t>(Component::tools);
    static constexpr std::size_t index(Component c) noexcept {
        return static_cast<std::size_t>(c);
    }
    static constexpr Component unite(Component first, Component next) noexcept {
        return first == next ? first : Component::unknown;
    }
    std::array<DiagnosticGroup, region_count> groups_;
    std::vector<ir::WireUnitSlice> slices_;
    std::vector<ir::WireUnit> pending_;
    std::uint64_t rows_ = 0, units_ = 0, non_dynamic_ = 0;
    // Only a system string can still change after its row is emitted. Keep
    // two independent candidate group digest states (original region and
    // mixed/unknown), and the unit digest. No retained original text bytes.
    struct TextDigest {
        CacheDigest unit;
        DiagnosticGroup original, mixed;
        std::uint64_t bytes = 0;
        bool fragment(std::string_view value) noexcept {
            if (value.size() > std::numeric_limits<std::uint64_t>::max() - bytes ||
                !unit.append(value) || !original.fragment(value) || !mixed.fragment(value))
                return false;
            bytes += value.size();
            return true;
        }
        bool begin(DiagnosticGroup first, DiagnosticGroup unknown) noexcept {
            original = first;
            mixed = unknown;
            return unit.initialize() && original.start_value() && mixed.start_value();
        }
    };
    struct StringSeam {
        Component original, claims;
        std::string suffix;
        TextDigest start, trimmed, current;
    };
    std::optional<StringSeam> seam_;
    ShapeStatus record(Component region, ir::WireDigest digest) {
        if (index(region) >= region_count || units_ == std::numeric_limits<std::uint64_t>::max())
            return invalid_shape_request("chat diagnostic unit extent");
        pending_.push_back({region, std::move(digest)});
        ++units_;
        non_dynamic_ += region != Component::dynamic;
        return {};
    }
    ShapeStatus append_unit(ir::Json const& value, Component region) {
        if (index(region) >= region_count)
            return invalid_shape_request("chat diagnostic component");
        auto encoded = diagnostic_json(value);
        if (auto* error = std::get_if<Failure>(&encoded))
            return std::move(*error);
        auto const& bytes = std::get<0>(encoded);
        auto digest = diagnostic_digest(bytes);
        if (auto* error = std::get_if<Failure>(&digest))
            return std::move(*error);
        if (!groups_[index(region)].append(bytes))
            return cache_digest_refused();
        return record(region, std::get<0>(digest));
    }
    static ShapeStatus fragment(TextDigest& state, std::string_view value) noexcept {
        return state.fragment(value) ? ShapeStatus{} : ShapeStatus(cache_digest_refused());
    }
    static ShapeStatus text(TextDigest& state, std::string_view value) {
        if (value.empty())
            return {};
        auto encoded = diagnostic_json(ir::Json(std::string(value)));
        if (auto* error = std::get_if<Failure>(&encoded))
            return std::move(*error);
        auto const& bytes = std::get<0>(encoded);
        return fragment(state, std::string_view(bytes).substr(1, bytes.size() - 2));
    }
    ShapeStatus set_text(TextDigest base, std::string_view value) {
        auto end = seam_trim_end(value);
        if (auto error = text(base, value.substr(0, end)))
            return error;
        seam_->trimmed = base;
        if (auto error = text(base, value.substr(end)))
            return error;
        seam_->current = base;
        return {};
    }

  public:
    enum class TextEdit : std::uint8_t { retain, replace_empty, append_trimmed };
    ShapeStatus begin() noexcept {
        return std::all_of(groups_.begin(), groups_.end(),
                           [](auto& group) { return group.begin(); })
                   ? ShapeStatus{}
                   : ShapeStatus(cache_digest_refused());
    }
    ShapeStatus close() {
        if (!seam_)
            return {};
        auto& row = *seam_;
        auto value = row.current;
        if (auto error = fragment(value, row.suffix))
            return error;
        ir::WireDigest digest;
        digest.bytes = value.bytes;
        if (SHA256_Final(digest.hash.data(), &value.unit.state) != 1)
            return cache_digest_refused();
        groups_[index(row.claims)] = row.claims == row.original ? value.original : value.mixed;
        if (auto error = record(row.claims, digest))
            return error;
        seam_.reset();
        return {};
    }
    ShapeStatus row(ir::Json const& item, Component region, bool string_seam) {
        if (seam_ || rows_ == std::numeric_limits<std::uint64_t>::max() ||
            index(region) >= region_count)
            return invalid_shape_request("chat diagnostic row extent");
        ++rows_;
        auto content = item.find("content");
        if (content != item.end() && content->is_array()) {
            ir::Json envelope = ir::Json::object();
            for (auto it = item.begin(); it != item.end(); ++it)
                if (it.key() != "content")
                    envelope[it.key()] = *it;
            if (auto error = append_unit(envelope, region))
                return error;
            for (auto const& block : *content)
                if (auto error = append_unit(block, region))
                    return error;
            return {};
        }
        if (!string_seam)
            return append_unit(item, region);
        if (content == item.end() || !content->is_string())
            return invalid_shape_request("chat diagnostic string seam");
        std::string before = "{", after;
        bool seen_content = false, first = true;
        for (auto it = item.begin(); it != item.end(); ++it) {
            auto& out = seen_content ? after : before;
            if (!first)
                out += ',';
            first = false;
            out += ir::Json(it.key()).dump();
            out += ':';
            if (it.key() == "content") {
                out += '"';
                after += '"';
                seen_content = true;
                continue;
            }
            auto encoded = diagnostic_json(*it);
            if (auto* error = std::get_if<Failure>(&encoded))
                return std::move(*error);
            out += std::get<0>(encoded);
        }
        after += '}';
        TextDigest base;
        if (!base.begin(groups_[index(region)], groups_[index(Component::unknown)]))
            return cache_digest_refused();
        if (auto error = fragment(base, before))
            return error;
        seam_.emplace(StringSeam{region, region, std::move(after), base, base, base});
        return set_text(base, content->get_ref<std::string const&>());
    }
    ShapeStatus merged_block(ir::Json const& block, Component first, Component next) {
        return append_unit(block, unite(first, next));
    }
    ShapeStatus guidance_block(ir::Json const& block, Component first) {
        return append_unit(block, first);
    }
    ShapeStatus merge_text(Component region, TextEdit edit, std::string_view value) {
        if (!seam_ || index(region) >= region_count)
            return invalid_shape_request("chat diagnostic merge seam");
        seam_->claims = unite(seam_->claims, region);
        switch (edit) {
        case TextEdit::retain:
            return {};
        case TextEdit::replace_empty:
            return set_text(seam_->start, value);
        case TextEdit::append_trimmed: {
            auto base = seam_->trimmed;
            if (auto error = fragment(base, "\\n\\n"))
                return error;
            return set_text(base, value);
        }
        }
        return invalid_shape_request("chat diagnostic text edit");
    }
    ShapeStatus guidance_text(std::string_view value, bool separator) {
        if (!seam_)
            return invalid_shape_request("chat diagnostic guidance seam");
        if (separator)
            if (auto error = fragment(seam_->current, "\\n\\n"))
                return error;
        return text(seam_->current, value);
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
    ShapeResult<ir::WireDescriptionRef> finish(ir::Json const& body, std::size_t actual_rows) {
        if (seam_ || rows_ != actual_rows)
            return invalid_shape_request("chat diagnostic final row extent");
        if (auto error = freeze())
            return std::move(*error);
        ir::WireDescriptionData data;
        data.count = units_;
        data.non_dynamic = non_dynamic_;
        data.slices = std::move(slices_);
        for (std::size_t i = 0; i < region_count; ++i) {
            auto digest = groups_[i].finish();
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
        // The portable codec puts reasoning after tools/tool_choice.
        ir::Json parameters = ir::Json::object();
        for (auto key : {"model", "tool_choice", "reasoning_effort"})
            if (body.contains(key))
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
