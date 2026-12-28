#pragma once
#include "../../include/pal_native/json_write.hpp"
#include <utility>
#include "../../include/pal_native/transfer.hpp"
#include "chat_marker_projection.hpp"
#include "chat_wire_diagnostics.hpp"

namespace pal::native_v1::model::shapes {

struct ChatMarkerTargets {
    std::optional<MarkerPath> first, last;
    void add(MarkerPath path) noexcept {
        if (!first)
            first.emplace(path);
        last.emplace(path);
    }
};
inline void chat_row_targets(ir::Json const* row, std::size_t item, ChatMarkerTargets* targets) {
    auto content = row->find("content");
    if (content == row->end())
        return;
    if (content->is_string()) {
        if (!content->get_ref<std::string const&>().empty())
            targets->add({item, MarkerLane::content, 0});
    } else if (content->is_array())
        for (std::size_t i = 0; i < content->size(); ++i) {
            auto const* block = &(*content)[i];
            if (!block->is_object())
                continue;
            auto type = block->find("type");
            if (type != block->end() &&
                (*type == "text" || *type == "image_url" || *type == "input_audio" ||
                 *type == "file" || *type == "refusal"))
                targets->add({item, MarkerLane::content, i});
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

    static ShapeStatus append(CacheDigest* digest, std::string_view bytes) noexcept {
        return digest->append(bytes) ? ShapeStatus{} : ShapeStatus(cache_digest_refused());
    }
    static ShapeStatus append_json(CacheDigest* digest, ir::Json const* value) {
        auto encoded = sorted_cache_json(value);
        if (std::holds_alternative<Failure>(encoded))
            return std::get<Failure>(transfer::move(encoded));
        return append(digest, std::get<0>(encoded));
    }
    struct TextRun {
        CacheDigest digest;
        ShapeStatus append_text(std::string_view text) {
            if (text.empty())
                return {};
            auto token = ir::Json(std::string(text));
            if (auto error = validate_wire_json(&token))
                return request_ir_failure(error->kind, std::string(error->diagnostic));
            auto encoded = token.dump();
            return append(&digest, std::string_view(encoded).substr(1, encoded.size() - 2));
        }
    };
    ShapeResult<std::uint64_t> raw_characters(std::uint64_t characters) const noexcept {
        if (characters < normalization_extra_ ||
            removed_controls_ >
                std::numeric_limits<std::uint64_t>::max() - (characters - normalization_extra_))
            return invalid_shape_request("chat raw span extent");
        return characters - normalization_extra_ + removed_controls_;
    }
    ShapeStatus account_controls(ir::Json const* raw) {
        if (!raw)
            return {};
        for (auto key : {"cache_control", "prompt_cache_breakpoint"}) {
            auto value = raw->find(key);
            if (value == raw->end())
                continue;
            auto encoded = sorted_cache_json(&*value);
            if (std::holds_alternative<Failure>(encoded))
                return std::get<Failure>(transfer::move(encoded));
            auto const* bytes = &std::get<0>(encoded);
            std::uint64_t extra = std::string_view(key).size() + 4; // comma, quotes, colon
            for (char c : *bytes)
                extra += (static_cast<unsigned char>(c) & 0xc0) != 0x80;
            if (extra > std::numeric_limits<std::uint64_t>::max() - removed_controls_)
                return invalid_shape_request("chat raw control extent");
            removed_controls_ += extra;
        }
        return {};
    }
    ShapeStatus capture_span(std::optional<SpanEnd>* slot, std::size_t item, CacheDigest digest,
                             std::string_view suffix = {}) {
        if (!digest.append(suffix))
            return cache_digest_refused();
        auto characters = raw_characters(digest.characters);
        if (std::holds_alternative<Failure>(characters))
            return std::get<Failure>(transfer::move(characters));
        slot->emplace(SpanEnd{item, std::get<0>(characters)});
        return {};
    }
    ShapeStatus snapshot(MarkerPath path, CacheDigest digest, std::string_view suffix,
                         std::string const* parent) {
        if (!digest.append(suffix))
            return cache_digest_refused();
        auto found = std::ranges::find(points_, path, &MarkerDigestPoint::path);
        if (found == points_.end())
            points_.push_back({path, digest, *parent});
        else {
            found->digest.restore(&digest);
            found->parent_type.assign(*parent);
        }
        return {};
    }
    static bool claimed(MarkerPath path, ChatMarkerTargets targets) noexcept {
        return targets.first == path || targets.last == path;
    }
    ShapeStatus close_row() {
        if (auto error = diagnostics_.close())
            return error;
        if (!open_)
            return {};
        auto* row = &*open_;
        if (!row->array && row->item) {
            auto path = MarkerPath{*row->item, MarkerLane::content, 0};
            auto candidates = index_->possible_paths();
            if (row->string_candidate ||
                std::binary_search(candidates.begin(), candidates.end(), path))
                if (auto error = snapshot(path, row->digest, row->suffix, &row->role))
                    return error;
        }
        if (auto error = append(&row->digest, row->suffix))
            return error;
        if (!row->array && row->item) {
            for (auto* span : {&context_, &draft_target_, &draft_row_})
                if (*span && (*span)->item == *row->item)
                    if (auto error = capture_span(&*span, *row->item, row->digest))
                        return error;
        }
        rolling_.restore(&row->digest);
        open_.reset();
        return {};
    }
    ShapeStatus append_block(ir::Json const* block, ChatMarkerTargets targets,
                             ir::Json const* raw = nullptr) {
        auto* row = &*open_;
        if (!row->array || row->blocks == std::numeric_limits<std::size_t>::max())
            return invalid_shape_request("chat audit block extent");
        if (row->blocks)
            if (auto error = append(&row->digest, ","))
                return error;
        if (auto error = append_json(&row->digest, block))
            return error;
        if (auto error = account_controls(raw))
            return error;
        if (row->item) {
            MarkerPath path{*row->item, MarkerLane::content, row->blocks};
            if (claimed(path, targets))
                if (auto error = snapshot(path, row->digest, row->suffix, &row->role))
                    return error;
            if (targets.last == path)
                if (auto error = capture_span(&draft_target_, *row->item, row->digest, row->suffix))
                    return error;
        }
        ++row->blocks;
        return {};
    }
    ShapeStatus set_text(CacheDigest base, std::string_view value) {
        auto* row = &*open_;
        if (!ir::valid_utf8(value))
            return request_ir_failure(
                ir::Error{ir::ErrorKind::schema, "invalid chat audit text UTF-8"});
        auto end = seam_trim_end(value);
        TextRun run{base};
        if (auto error = run.append_text(value.substr(0, end)))
            return error;
        row->trimmed.restore(&run.digest);
        if (auto error = run.append_text(value.substr(end)))
            return error;
        row->digest.restore(&run.digest);
        return {};
    }
    ShapeStatus begin_row(ir::Json const* row, std::optional<std::size_t> item, bool mergeable,
                          ChatMarkerTargets targets, ir::Json const* raw = nullptr,
                          ir::WireComponent region = ir::WireComponent::history) {
        if (auto error = close_row())
            return error;
        if (!row->is_object() || actual_rows_ == std::numeric_limits<std::size_t>::max())
            return invalid_shape_request("chat audit row extent");
        if (actual_rows_++)
            if (auto error = append(&rolling_, ","))
                return error;
        if (auto error = account_controls(raw))
            return error;
        auto content = row->find("content");
        bool string_seam = mergeable && row->at("role") == "system" && content != row->end() &&
                           content->is_string();
        if (auto error = diagnostics_.row(&(raw ? *raw : *row), region, string_seam))
            return error;
        if (content == row->end() || (!content->is_array() && !content->is_string()))
            return append_json(&rolling_, row);
        // Split the sorted row at content. Every truncated candidate retains
        // exactly the other fields of the completed provider row.
        auto split = CanonicalRow::split(row);
        if (std::holds_alternative<Failure>(split))
            return std::get<Failure>(transfer::move(split));
        auto fields = std::get<CanonicalRow>(transfer::move(split));
        auto base = rolling_;
        if (!base.append(fields.before))
            return cache_digest_refused();
        auto parent = marker_parent_type(row);
        if (content->is_array()) {
            if (!base.append("["))
                return cache_digest_refused();
            open_.emplace(OpenRow{item, transfer::move(parent), "]" + transfer::move(fields).after,
                                  true, mergeable, region, base, base, base});
            auto raw_content = raw ? raw->find("content") : row->end();
            std::size_t block_index = 0;
            for (auto block = (*content).cbegin(); block != (*content).cend(); ++block) {
                auto raw_block = raw && raw_content != raw->end() && raw_content->is_array()
                                     ? &(*raw_content)[block_index]
                                     : nullptr;
                if (auto error = append_block(&*block, targets, raw_block))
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
            if (!base.append("[{\"text\":\""))
                return cache_digest_refused();
            open_.emplace(OpenRow{item, transfer::move(parent),
                                  "\",\"type\":\"text\"}]" + transfer::move(fields).after, false,
                                  mergeable, region, base, base, base});
            auto const* value = &content->get_ref<std::string const&>();
            if (auto error = set_text(base, *value))
                return error;
            open_->nonempty = !value->empty();
            open_->nonblank = seam_trim_end(*value) != 0;
            open_->string_candidate = item && claimed({*item, MarkerLane::content, 0}, targets);
        }
        return {};
    }
    ShapeStatus span_end(std::size_t item, ChatMarkerTargets targets, bool new_row) {
        if (!targets.last && !new_row)
            return {};
        CacheDigest digest = open_ ? open_->digest : rolling_;
        if (targets.last && open_ && open_->array) {
            if (!draft_target_ || draft_target_->item != item)
                return invalid_shape_request("chat context boundary missing");
            return {};
        }
        auto* slot = &(targets.last ? draft_target_ : draft_row_);
        return capture_span(slot, item, digest,
                            open_ ? std::string_view(open_->suffix) : std::string_view{});
    }
    // Generated rows carry no logical message or marker identity.
    struct Supplement {
        ir::Json value;
        ShapeStatus row(ChatPrefixAudit* audit) const {
            return audit->begin_row(&value, {}, false, {});
        }
        ShapeStatus block(ChatPrefixAudit* audit) const {
            if (auto error = audit->diagnostics_.guidance_block(&value, audit->open_->region))
                return error;
            return audit->append_block(&value, {});
        }
    };
    ShapeStatus append_guidance() {
        if (guidance_.empty())
            return {};
        if (!open_) {
            prepended_ = true;
            ir::Json row = {{"role", "system"}, {"content", guidance_}};
            return Supplement{transfer::move(row)}.row(this);
        }
        if (open_->array) {
            ir::Json block = {{"type", "text"}, {"text", guidance_}};
            return Supplement{transfer::move(block)}.block(this);
        }
        if (auto error = diagnostics_.guidance_text(guidance_, open_->nonempty))
            return error;
        if (open_->nonempty)
            if (auto error = append(&open_->digest, "\\n\\n"))
                return error;
        TextRun run{open_->digest};
        if (auto error = run.append_text(guidance_))
            return error;
        open_->digest.restore(&run.digest);
        open_->nonempty = true;
        return {};
    }

  public:
    explicit ChatPrefixAudit(std::string guidance = {}) : guidance_(transfer::move(guidance)) {}
    bool leading() const noexcept {
        return leading_;
    }
    ShapeStatus begin(MarkerPolicy policy, StrategyAccess strategy) {
        if (index_)
            return {};
        index_.emplace(policy, transfer::move(strategy));
        if (!rolling_.initialize())
            return cache_digest_refused();
        if (auto error = diagnostics_.begin())
            return error;
        return append(&rolling_, "{\"messages\":[");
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
    ShapeStatus row(ir::Json const* row, bool mergeable, ChatMarkerTargets* targets,
                    ir::Region prompt_region, ir::Json const* raw = nullptr) {
        auto region = diagnostic_region(prompt_region);
        auto role = row->find("role");
        if (role == row->end() || !role->is_string())
            return invalid_shape_request("chat audit row role");
        if (*role != "system")
            if (auto error = leave_head())
                return error;
        auto content = row->find("content");
        if (mergeable && open_ && open_->mergeable && open_->item && *role == open_->role &&
            content != row->end()) {
            if (*role == "user" && open_->array && content->is_array()) {
                if (content->size() > std::numeric_limits<std::size_t>::max() - open_->blocks)
                    return invalid_shape_request("chat audit merged blocks");
                ChatMarkerTargets merged;
                if (!content->empty()) {
                    merged.add({*open_->item, MarkerLane::content, open_->blocks});
                    merged.add(
                        {*open_->item, MarkerLane::content, open_->blocks + content->size() - 1});
                    targets->add(*merged.first);
                    targets->add(*merged.last);
                }
                for (auto block = (*content).cbegin(); block != (*content).cend(); ++block) {
                    if (auto error = diagnostics_.merged_block(&*block, open_->region, region))
                        return error;
                    if (auto error = append_block(&*block, merged))
                        return error;
                }
                return span_end(*open_->item, merged, false);
            }
            if (*role == "system" && !open_->array && content->is_string()) {
                auto const* right = &content->get_ref<std::string const&>();
                if (!ir::valid_utf8(*right))
                    return request_ir_failure(
                        ir::Error{ir::ErrorKind::schema, "invalid chat audit merge UTF-8"});
                auto begin = seam_trim_begin(*right);
                if (open_->nonblank && begin < right->size()) {
                    if (auto error = diagnostics_.merge_text(
                            region, ChatWireDiagnostics::TextEdit::append_trimmed,
                            std::string_view(*right).substr(begin)))
                        return error;
                    auto base = open_->trimmed;
                    if (!base.append("\\n\\n"))
                        return cache_digest_refused();
                    if (auto error = set_text(base, std::string_view(*right).substr(begin)))
                        return error;
                } else if (!open_->nonempty) {
                    if (auto error = diagnostics_.merge_text(
                            region, ChatWireDiagnostics::TextEdit::replace_empty, *right))
                        return error;
                    if (auto error = set_text(open_->start, *right))
                        return error;
                    open_->nonempty = !right->empty();
                    open_->nonblank = begin < right->size();
                } else if (auto error = diagnostics_.merge_text(
                               region, ChatWireDiagnostics::TextEdit::retain, {}))
                    return error;
                ChatMarkerTargets merged;
                merged.add({*open_->item, MarkerLane::content, 0});
                targets->add(*merged.last);
                return span_end(*open_->item, merged, false);
            }
        }
        if (logical_rows_ == std::numeric_limits<std::size_t>::max())
            return invalid_shape_request("chat audit logical row extent");
        auto item = logical_rows_++;
        ChatMarkerTargets row_targets;
        chat_row_targets(row, item, &row_targets);
        if (row_targets.first)
            targets->add(*row_targets.first);
        if (row_targets.last)
            targets->add(*row_targets.last);
        if (auto error = begin_row(row, item, mergeable, row_targets, raw, region))
            return error;
        return span_end(item, row_targets, true);
    }
    void observe(ir::MessageView message, ChatMarkerTargets targets) {
        index_->observe(message, targets.last,
                        message.continuity_start() ? targets.first : std::nullopt);
        if (draft_target_)
            context_.emplace(*draft_target_);
        else if (draft_row_)
            context_.emplace(*draft_row_);
        draft_target_.reset();
        draft_row_.reset();
        freeze();
    }
    void freeze() {
        if (!index_)
            return;
        auto candidates = index_->possible_paths();
        auto obsolete = std::ranges::remove_if(
            points_,
            [allowed = std::span(candidates)](MarkerPath path) {
                return !std::ranges::binary_search(allowed, path);
            },
            &MarkerDigestPoint::path);
        points_.erase(obsolete.begin(), obsolete.end());
    }
    ShapeStatus freeze_units() {
        return diagnostics_.freeze();
    }
    ShapeResult<GenerationEvidence> finish(ir::Json const* body) {
        if (!index_ || !body->contains("prompt_cache_key") ||
            !body->at("prompt_cache_key").is_string())
            return invalid_shape_request("chat audit missing affinity");
        if (auto error = leave_head())
            return *transfer::move(error);
        if (!logical_rows_) {
            ir::Json row = {{"role", "user"}, {"content", "Continue."}};
            if (auto error = Supplement{transfer::move(row)}.row(this))
                return *transfer::move(error);
        }
        if (auto error = close_row())
            return *transfer::move(error);
        ir::Json fields = ir::Json::object();
        for (auto it = body->begin(); it != body->end(); ++it) {
            auto const* key = &it.key();
            if (*key == "messages" || *key == "max_tokens" || *key == "max_output_tokens" ||
                *key == "temperature" || *key == "prompt_cache_key" || *key == "session_id" ||
                *key == "prompt_cache_options")
                continue;
            if (*key < "messages")
                return invalid_shape_request("chat audit unexpected leading field");
            wire_json::put(&fields, *key, *it);
        }
        auto encoded = CanonicalValue{transfer::move(fields)}.encode();
        if (std::holds_alternative<Failure>(encoded))
            return std::get<Failure>(transfer::move(encoded));
        auto const* value = &std::get<0>(encoded);
        std::string suffix = "]";
        if (value->size() > 2) {
            suffix += ',';
            suffix.append(*value, 1, value->size() - 2);
        }
        suffix += '}';
        std::uint64_t context_estimate = 0;
        if (context_) {
            auto chars = context_->raw_characters;
            for (char raw_byte : suffix) {
                auto ch = static_cast<unsigned char>(raw_byte);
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
                                     body->at("prompt_cache_key").get<std::string>(),
                                     0,
                                     context_estimate,
                                     false,
                                     {},
                                     CacheMarkerRoot::messages};
        auto selection = index_->select();
        auto selected = std::exchange(selection.paths, {});
        auto needed = selected;
        if (auto frontier = index_->frontier();
            frontier && !std::binary_search(needed.begin(), needed.end(), *frontier)) {
            needed.push_back(*frontier);
            std::sort(needed.begin(), needed.end());
        }
        for (auto path : needed) {
            auto found = std::ranges::find(points_, path, &MarkerDigestPoint::path);
            if (found == points_.end())
                return invalid_shape_request("chat audit boundary missing");
            auto digest = found->digest;
            if (!digest.append(suffix))
                return cache_digest_refused();
            auto estimate = digest.token_estimate();
            evidence.estimated_prefix_tokens = std::max(evidence.estimated_prefix_tokens, estimate);
            if (!std::binary_search(selected.begin(), selected.end(), path))
                continue;
            auto owner = index_->owner(path);
            if (!owner)
                return invalid_shape_request("chat audit boundary owner missing");
            auto fingerprint = digest.hex();
            if (std::holds_alternative<Failure>(fingerprint))
                return std::get<Failure>(transfer::move(fingerprint));
            evidence.points.push_back(
                {index_->label(path, selected.back(), selection.anchor), path.lane,
                 path.item + (prepended_ ? 1 : 0), path.block, owner->position,
                 owner->closed_anchor, owner->message_id, std::get<0>(transfer::move(fingerprint)),
                 estimate, found->parent_type, owner->continuity_only, CacheMarkerRoot::messages});
        }
        auto description = diagnostics_.finish(body, actual_rows_);
        if (std::holds_alternative<Failure>(description))
            return std::get<Failure>(transfer::move(description));
        return GenerationEvidence{transfer::move(evidence),
                                  std::get<0>(transfer::move(description))};
    }
};
}
