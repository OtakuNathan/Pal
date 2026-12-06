#pragma once
#include "chat_marker_projection.hpp"
#include "chat_wire_diagnostics.hpp"

namespace pal::native_v1::model::shapes {

struct ChatMarkerTargets {
    std::optional<MarkerPath> first, last;
    void add(MarkerPath path) noexcept {
        if (!first)
            first = path;
        last = path;
    }
};
inline void chat_row_targets(ir::Json const& row, std::size_t item, ChatMarkerTargets& targets) {
    auto content = row.find("content");
    if (content == row.end())
        return;
    if (content->is_string()) {
        if (!content->get_ref<std::string const&>().empty())
            targets.add({item, MarkerLane::content, 0});
    } else if (content->is_array())
        for (std::size_t i = 0; i < content->size(); ++i) {
            auto const& block = (*content)[i];
            if (!block.is_object())
                continue;
            auto type = block.find("type");
            if (type != block.end() &&
                (*type == "text" || *type == "image_url" || *type == "input_audio" ||
                 *type == "file" || *type == "refusal"))
                targets.add({item, MarkerLane::content, i});
        }
}

// The audited prefix is normalized, sorted JSON, not the request's ordered
// upload bytes. Only fixed-size rolling SHA states are retained for an open
// string/array seam. Changing root guidance invalidates this evidence view,
// but does not change the independent frozen upload projection.
class ChatPrefixAudit {
    struct OpenRow {
        std::optional<std::size_t> item;
        std::string role, suffix;
        bool array, mergeable;
        ir::WireComponent region;
        CacheDigest start, digest, trimmed;
        std::size_t blocks = 0;
        bool nonempty = false, nonblank = false, string_candidate = false;
    };
    std::string guidance_;
    std::optional<MarkerIndex> index_;
    CacheDigest rolling_;
    std::optional<OpenRow> open_;
    std::vector<MarkerDigestPoint> points_;
    ChatWireDiagnostics diagnostics_;
    struct SpanEnd {
        std::size_t item;
        std::uint64_t raw_characters;
    };
    std::uint64_t normalization_extra_ = 0, removed_controls_ = 0;
    // Context accounting follows the last semantic span, which need not be
    // the final wire block (e.g. unclaimed root guidance on a system array).
    std::optional<SpanEnd> context_, draft_target_, draft_row_;
    std::size_t logical_rows_ = 0, actual_rows_ = 0;
    bool leading_ = true, prepended_ = false;

    static ShapeStatus append(CacheDigest& digest, std::string_view bytes) noexcept {
        return digest.append(bytes) ? ShapeStatus{} : ShapeStatus(cache_digest_refused());
    }
    static ShapeStatus append_json(CacheDigest& digest, ir::Json const& value) {
        auto encoded = sorted_cache_json(value);
        if (auto* error = std::get_if<Failure>(&encoded))
            return std::move(*error);
        return append(digest, std::get<0>(encoded));
    }
    static ShapeStatus append_text(CacheDigest& digest, std::string_view text) {
        if (text.empty())
            return {};
        auto encoded = dump_wire(ir::Json(std::string(text)));
        if (auto* error = std::get_if<Failure>(&encoded))
            return std::move(*error);
        auto const& value = std::get<0>(encoded);
        return append(digest, std::string_view(value).substr(1, value.size() - 2));
    }
    ShapeResult<std::uint64_t> raw_characters(CacheDigest const& digest) const noexcept {
        if (digest.characters < normalization_extra_ ||
            removed_controls_ > std::numeric_limits<std::uint64_t>::max() -
                                    (digest.characters - normalization_extra_))
            return invalid_shape_request("chat raw span extent");
        return digest.characters - normalization_extra_ + removed_controls_;
    }
    ShapeStatus account_controls(ir::Json const* raw) {
        if (!raw)
            return {};
        for (auto key : {"cache_control", "prompt_cache_breakpoint"}) {
            auto value = raw->find(key);
            if (value == raw->end())
                continue;
            auto encoded = sorted_cache_json(*value);
            if (auto* error = std::get_if<Failure>(&encoded))
                return std::move(*error);
            auto const& bytes = std::get<0>(encoded);
            std::uint64_t extra = std::string_view(key).size() + 4; // comma, quotes, colon
            for (unsigned char c : bytes)
                extra += (c & 0xc0) != 0x80;
            if (extra > std::numeric_limits<std::uint64_t>::max() - removed_controls_)
                return invalid_shape_request("chat raw control extent");
            removed_controls_ += extra;
        }
        return {};
    }
    ShapeStatus capture_span(std::optional<SpanEnd>& slot, std::size_t item, CacheDigest digest,
                             std::string_view suffix = {}) {
        if (auto error = append(digest, suffix))
            return error;
        auto characters = raw_characters(digest);
        if (auto* error = std::get_if<Failure>(&characters))
            return std::move(*error);
        slot = SpanEnd{item, std::get<0>(characters)};
        return {};
    }
    ShapeStatus snapshot(MarkerPath path, CacheDigest digest, std::string_view suffix,
                         std::string const& parent) {
        if (auto error = append(digest, suffix))
            return error;
        auto found = std::find_if(points_.begin(), points_.end(),
                                  [&](auto const& point) { return point.path == path; });
        MarkerDigestPoint point{path, digest, parent};
        if (found == points_.end())
            points_.push_back(std::move(point));
        else
            *found = std::move(point);
        return {};
    }
    static bool claimed(MarkerPath path, ChatMarkerTargets const& targets) noexcept {
        return targets.first == path || targets.last == path;
    }
    ShapeStatus close_row() {
        if (auto error = diagnostics_.close())
            return error;
        if (!open_)
            return {};
        auto& row = *open_;
        if (!row.array && row.item) {
            auto path = MarkerPath{*row.item, MarkerLane::content, 0};
            auto candidates = index_->possible_paths();
            if (row.string_candidate ||
                std::binary_search(candidates.begin(), candidates.end(), path))
                if (auto error = snapshot(path, row.digest, row.suffix, row.role))
                    return error;
        }
        if (auto error = append(row.digest, row.suffix))
            return error;
        if (!row.array && row.item) {
            for (auto* span : {&context_, &draft_target_, &draft_row_})
                if (*span && (*span)->item == *row.item)
                    if (auto error = capture_span(*span, *row.item, row.digest))
                        return error;
        }
        rolling_ = row.digest;
        open_.reset();
        return {};
    }
    ShapeStatus append_block(ir::Json const& block, ChatMarkerTargets const& targets,
                             ir::Json const* raw = nullptr) {
        auto& row = *open_;
        if (!row.array || row.blocks == std::numeric_limits<std::size_t>::max())
            return invalid_shape_request("chat audit block extent");
        if (row.blocks)
            if (auto error = append(row.digest, ","))
                return error;
        if (auto error = append_json(row.digest, block))
            return error;
        if (auto error = account_controls(raw))
            return error;
        if (row.item) {
            MarkerPath path{*row.item, MarkerLane::content, row.blocks};
            if (claimed(path, targets))
                if (auto error = snapshot(path, row.digest, row.suffix, row.role))
                    return error;
            if (targets.last == path)
                if (auto error = capture_span(draft_target_, *row.item, row.digest, row.suffix))
                    return error;
        }
        ++row.blocks;
        return {};
    }
    ShapeStatus set_text(CacheDigest base, std::string_view value) {
        auto& row = *open_;
        if (!ir::valid_utf8(value))
            return request_ir_failure({ir::ErrorKind::schema, "invalid chat audit text UTF-8"});
        auto end = seam_trim_end(value);
        if (auto error = append_text(base, value.substr(0, end)))
            return error;
        row.trimmed = base;
        if (auto error = append_text(base, value.substr(end)))
            return error;
        row.digest = base;
        return {};
    }
    ShapeStatus begin_row(ir::Json const& row, std::optional<std::size_t> item, bool mergeable,
                          ChatMarkerTargets const& targets, ir::Json const* raw = nullptr,
                          ir::WireComponent region = ir::WireComponent::history) {
        if (auto error = close_row())
            return error;
        if (!row.is_object() || actual_rows_ == std::numeric_limits<std::size_t>::max())
            return invalid_shape_request("chat audit row extent");
        if (actual_rows_++)
            if (auto error = append(rolling_, ","))
                return error;
        if (auto error = account_controls(raw))
            return error;
        auto content = row.find("content");
        bool string_seam =
            mergeable && row.at("role") == "system" && content != row.end() && content->is_string();
        if (auto error = diagnostics_.row(raw ? *raw : row, region, string_seam))
            return error;
        if (content == row.end() || (!content->is_array() && !content->is_string()))
            return append_json(rolling_, row);
        // Split the sorted row at content. Every truncated candidate retains
        // exactly the other fields of the completed provider row.
        std::vector<std::string_view> keys;
        keys.reserve(row.size());
        for (auto it = row.begin(); it != row.end(); ++it)
            keys.push_back(it.key());
        std::sort(keys.begin(), keys.end());
        std::string before = "{", after;
        bool at_content = false, first = true;
        for (auto key : keys) {
            auto& out = at_content ? after : before;
            if (!first)
                out += ',';
            first = false;
            out += ir::Json(std::string(key)).dump();
            out += ':';
            if (key == "content") {
                at_content = true;
                continue;
            }
            auto value = sorted_cache_json(*row.find(key));
            if (auto* error = std::get_if<Failure>(&value))
                return std::move(*error);
            out += std::get<0>(value);
        }
        after += '}';
        auto base = rolling_;
        if (auto error = append(base, before))
            return error;
        auto parent = marker_parent_type(row);
        if (content->is_array()) {
            if (auto error = append(base, "["))
                return error;
            open_.emplace(OpenRow{item, std::move(parent), "]" + std::move(after), true, mergeable,
                                  region, base, base, base});
            auto raw_content = raw ? raw->find("content") : row.end();
            std::size_t block_index = 0;
            for (auto const& block : *content) {
                auto raw_block = raw && raw_content != raw->end() && raw_content->is_array()
                                     ? &(*raw_content)[block_index]
                                     : nullptr;
                if (auto error = append_block(block, targets, raw_block))
                    return error;
                ++block_index;
            }
        } else {
            // Portable reminder spans are measured before Chat text normalization.
            constexpr auto extra = std::string_view("[{\"text\":").size() +
                                   std::string_view(",\"type\":\"text\"}]").size();
            if (extra > std::numeric_limits<std::uint64_t>::max() - normalization_extra_)
                return invalid_shape_request("chat normalization extent");
            normalization_extra_ += extra;
            if (auto error = append(base, "[{\"text\":\""))
                return error;
            open_.emplace(OpenRow{item, std::move(parent),
                                  "\",\"type\":\"text\"}]" + std::move(after), false, mergeable,
                                  region, base, base, base});
            auto const& value = content->get_ref<std::string const&>();
            if (auto error = set_text(base, value))
                return error;
            open_->nonempty = !value.empty();
            open_->nonblank = seam_trim_end(value) != 0;
            open_->string_candidate = item && claimed({*item, MarkerLane::content, 0}, targets);
        }
        return {};
    }
    ShapeStatus span_end(std::size_t item, ChatMarkerTargets const& targets, bool new_row) {
        if (!targets.last && !new_row)
            return {};
        CacheDigest digest = open_ ? open_->digest : rolling_;
        if (targets.last && open_ && open_->array) {
            if (!draft_target_ || draft_target_->item != item)
                return invalid_shape_request("chat context boundary missing");
            return {};
        }
        auto& slot = targets.last ? draft_target_ : draft_row_;
        return capture_span(slot, item, digest,
                            open_ ? std::string_view(open_->suffix) : std::string_view{});
    }
    ShapeStatus append_guidance() {
        if (guidance_.empty())
            return {};
        if (!open_) {
            prepended_ = true;
            return begin_row(ir::Json{{"role", "system"}, {"content", guidance_}}, {}, false, {});
        }
        if (open_->array) {
            ir::Json block = {{"type", "text"}, {"text", guidance_}};
            if (auto error = diagnostics_.guidance_block(block, open_->region))
                return error;
            return append_block(block, {});
        }
        if (auto error = diagnostics_.guidance_text(guidance_, open_->nonempty))
            return error;
        if (open_->nonempty)
            if (auto error = append(open_->digest, "\\n\\n"))
                return error;
        if (auto error = append_text(open_->digest, guidance_))
            return error;
        open_->nonempty = true;
        return {};
    }

  public:
    explicit ChatPrefixAudit(std::string guidance = {}) : guidance_(std::move(guidance)) {}
    bool leading() const noexcept {
        return leading_;
    }
    ShapeStatus begin(MarkerPolicy policy, StrategyAccess strategy) {
        if (index_)
            return {};
        index_.emplace(policy, std::move(strategy));
        if (!rolling_.initialize())
            return cache_digest_refused();
        if (auto error = diagnostics_.begin())
            return error;
        return append(rolling_, "{\"messages\":[");
    }
    ShapeStatus leave_head() {
        if (!leading_)
            return {};
        if (auto error = append_guidance())
            return error;
        if (auto error = close_row())
            return error;
        leading_ = false;
        return {};
    }
    ShapeStatus row(ir::Json const& row, bool mergeable, ChatMarkerTargets& targets,
                    ir::Region prompt_region, ir::Json const* raw = nullptr) {
        auto region = diagnostic_region(prompt_region);
        auto role = row.find("role");
        if (role == row.end() || !role->is_string())
            return invalid_shape_request("chat audit row role");
        if (*role != "system")
            if (auto error = leave_head())
                return error;
        auto content = row.find("content");
        if (mergeable && open_ && open_->mergeable && open_->item && *role == open_->role &&
            content != row.end()) {
            if (*role == "user" && open_->array && content->is_array()) {
                if (content->size() > std::numeric_limits<std::size_t>::max() - open_->blocks)
                    return invalid_shape_request("chat audit merged blocks");
                ChatMarkerTargets merged;
                if (!content->empty()) {
                    merged.add({*open_->item, MarkerLane::content, open_->blocks});
                    merged.add(
                        {*open_->item, MarkerLane::content, open_->blocks + content->size() - 1});
                    targets.add(*merged.first);
                    targets.add(*merged.last);
                }
                for (auto const& block : *content) {
                    if (auto error = diagnostics_.merged_block(block, open_->region, region))
                        return error;
                    if (auto error = append_block(block, merged))
                        return error;
                }
                return span_end(*open_->item, merged, false);
            }
            if (*role == "system" && !open_->array && content->is_string()) {
                auto const& right = content->get_ref<std::string const&>();
                if (!ir::valid_utf8(right))
                    return request_ir_failure(
                        {ir::ErrorKind::schema, "invalid chat audit merge UTF-8"});
                auto begin = seam_trim_begin(right);
                if (open_->nonblank && begin < right.size()) {
                    if (auto error = diagnostics_.merge_text(
                            region, ChatWireDiagnostics::TextEdit::append_trimmed,
                            std::string_view(right).substr(begin)))
                        return error;
                    auto base = open_->trimmed;
                    if (auto error = append(base, "\\n\\n"))
                        return error;
                    if (auto error = set_text(base, std::string_view(right).substr(begin)))
                        return error;
                } else if (!open_->nonempty) {
                    if (auto error = diagnostics_.merge_text(
                            region, ChatWireDiagnostics::TextEdit::replace_empty, right))
                        return error;
                    if (auto error = set_text(open_->start, right))
                        return error;
                    open_->nonempty = !right.empty();
                    open_->nonblank = begin < right.size();
                } else if (auto error = diagnostics_.merge_text(
                               region, ChatWireDiagnostics::TextEdit::retain, {}))
                    return error;
                ChatMarkerTargets merged;
                merged.add({*open_->item, MarkerLane::content, 0});
                targets.add(*merged.last);
                return span_end(*open_->item, merged, false);
            }
        }
        if (logical_rows_ == std::numeric_limits<std::size_t>::max())
            return invalid_shape_request("chat audit logical row extent");
        auto item = logical_rows_++;
        ChatMarkerTargets row_targets;
        chat_row_targets(row, item, row_targets);
        if (row_targets.first)
            targets.add(*row_targets.first);
        if (row_targets.last)
            targets.add(*row_targets.last);
        if (auto error = begin_row(row, item, mergeable, row_targets, raw, region))
            return error;
        return span_end(item, row_targets, true);
    }
    void observe(ir::MessageView message, ChatMarkerTargets targets) {
        index_->observe(message, targets.last,
                        message.metadata.continuity_start() ? targets.first : std::nullopt);
        if (draft_target_)
            context_ = std::move(draft_target_);
        else if (draft_row_)
            context_ = std::move(draft_row_);
        draft_target_.reset();
        draft_row_.reset();
        freeze();
    }
    void freeze() {
        if (!index_)
            return;
        auto candidates = index_->possible_paths();
        std::erase_if(points_, [&](auto const& point) {
            return !std::binary_search(candidates.begin(), candidates.end(), point.path);
        });
    }
    ShapeStatus freeze_units() {
        return diagnostics_.freeze();
    }
    ShapeResult<GenerationEvidence> finish(ir::Json const& body) {
        if (!index_ || !body.contains("prompt_cache_key") ||
            !body.at("prompt_cache_key").is_string())
            return invalid_shape_request("chat audit missing affinity");
        if (auto error = leave_head())
            return std::move(*error);
        if (!logical_rows_) {
            if (auto error =
                    begin_row(ir::Json{{"role", "user"}, {"content", "Continue."}}, {}, false, {}))
                return std::move(*error);
        }
        if (auto error = close_row())
            return std::move(*error);
        ir::Json fields = ir::Json::object();
        for (auto it = body.begin(); it != body.end(); ++it) {
            auto const& key = it.key();
            if (key == "messages" || key == "max_tokens" || key == "max_output_tokens" ||
                key == "temperature" || key == "prompt_cache_key" || key == "session_id" ||
                key == "prompt_cache_options")
                continue;
            if (key < "messages")
                return invalid_shape_request("chat audit unexpected leading field");
            fields[key] = *it;
        }
        auto encoded = sorted_cache_json(fields);
        if (auto* error = std::get_if<Failure>(&encoded))
            return std::move(*error);
        auto const& value = std::get<0>(encoded);
        std::string suffix = "]";
        if (value.size() > 2) {
            suffix += ',';
            suffix.append(value, 1, value.size() - 2);
        }
        suffix += '}';
        std::uint64_t context_estimate = 0;
        if (context_) {
            auto chars = context_->raw_characters;
            for (unsigned char ch : suffix) {
                if ((ch & 0xc0) == 0x80)
                    continue;
                if (chars == std::numeric_limits<std::uint64_t>::max())
                    return invalid_shape_request("chat context extent");
                ++chars;
            }
            context_estimate = std::max<std::uint64_t>(1, chars / 4 + (chars % 4 != 0));
        }
        auto policy = index_->policy();
        CacheMarkerEvidence evidence{policy.mode,
                                     policy.gateway,
                                     policy.limit,
                                     body.at("prompt_cache_key").get<std::string>(),
                                     0,
                                     context_estimate,
                                     false,
                                     {},
                                     CacheMarkerRoot::messages};
        auto selection = index_->select();
        auto selected = std::move(selection.paths);
        auto needed = selected;
        if (auto frontier = index_->frontier();
            frontier && !std::binary_search(needed.begin(), needed.end(), *frontier)) {
            needed.push_back(*frontier);
            std::sort(needed.begin(), needed.end());
        }
        for (auto path : needed) {
            auto found = std::find_if(points_.begin(), points_.end(),
                                      [&](auto const& point) { return point.path == path; });
            if (found == points_.end())
                return invalid_shape_request("chat audit boundary missing");
            auto digest = found->digest;
            if (auto error = append(digest, suffix))
                return std::move(*error);
            auto estimate = digest.token_estimate();
            evidence.estimated_prefix_tokens = std::max(evidence.estimated_prefix_tokens, estimate);
            if (!std::binary_search(selected.begin(), selected.end(), path))
                continue;
            auto owner = index_->owner(path);
            if (!owner)
                return invalid_shape_request("chat audit boundary owner missing");
            auto fingerprint = digest.hex();
            if (auto* error = std::get_if<Failure>(&fingerprint))
                return std::move(*error);
            evidence.points.push_back(
                {index_->label(path, selected.back(), selection.anchor), path.lane,
                 path.item + (prepended_ ? 1 : 0), path.block, owner->position,
                 owner->closed_anchor, owner->message_id, std::move(std::get<0>(fingerprint)),
                 estimate, found->parent_type, owner->continuity_only, CacheMarkerRoot::messages});
        }
        auto description = diagnostics_.finish(body, actual_rows_);
        if (auto* error = std::get_if<Failure>(&description))
            return std::move(*error);
        return GenerationEvidence{std::move(evidence), std::move(std::get<0>(description))};
    }
};
}
