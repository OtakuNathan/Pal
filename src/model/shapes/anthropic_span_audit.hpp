#pragma once
#include "anthropic_cache_book.hpp"
#include "marker_digest.hpp"
#include "frozen_projection.hpp"
#include <memory>

namespace pal::native_v1::model::shapes::anthropic_cache {

inline bool cacheable_block(ir::Json const& value) noexcept {
    if (!value.is_object())
        return false;
    auto type = value.find("type");
    return type != value.end() && (*type == "text" || *type == "image" || *type == "document" ||
                                   *type == "tool_use" || *type == "tool_result");
}
struct Draft {
    std::string message_id;
    ir::Region region;
    bool complete;
    std::uint64_t position;
    std::optional<Path> target;
    // A system boundary is a top-level system index. A chronological
    // boundary owns the rolling canonical messages digest after its row's
    // exact closing fields, not the full history or serialized prefix.
    std::variant<std::monostate, std::uint64_t, CacheDigest> prefix;
    Parent parent;
};
class SpanAudit {
    struct Batch {
        const std::vector<Draft> facts;
        const std::map<std::string, std::size_t, std::less<>> identities;
        static auto index(std::vector<Draft> const& values) {
            std::map<std::string, std::size_t, std::less<>> result;
            for (std::size_t i = 0; i < values.size(); ++i)
                result.emplace(values[i].message_id, i);
            return result;
        }
        explicit Batch(std::vector<Draft> values)
            : facts(std::move(values)), identities(index(facts)) {}
    };
    // Shared immutable snapshots are local to this shape image and owner loop;
    // no image-local control block crosses the endpoint or Portal boundary.
    std::vector<std::shared_ptr<Batch const>> batches_;
    std::vector<Draft> pending_;
    std::array<std::optional<Draft>, 3> latest_;
    std::optional<Draft> last_;
    std::vector<http::UploadChunk> system_pins_;
    std::vector<std::string> system_tail_;
    CacheDigest rolling_;
    bool begun_ = false, raw_controls_ = false;
    std::uint64_t position_ = 0, rows_ = 0;
    struct OpenRow {
        std::uint64_t item, blocks = 0;
        CacheDigest digest;
        std::string suffix;
        std::optional<std::pair<Path, CacheDigest>> last_cacheable;
        bool scoped = false;
        Parent parent = Parent::unknown;
    };
    std::optional<OpenRow> open_;
    static ShapeStatus append(CacheDigest& digest, std::string_view bytes) noexcept {
        return digest.append(bytes) ? ShapeStatus{} : ShapeStatus(cache_digest_refused());
    }
    static ShapeStatus json(CacheDigest& digest, ir::Json const& value) {
        auto encoded = sorted_cache_json(value);
        if (auto* error = std::get_if<Failure>(&encoded))
            return std::move(*error);
        return append(digest, std::get<0>(encoded));
    }
    static std::optional<std::size_t> region_slot(ir::Region region) noexcept {
        if (region == ir::Region::stable_system)
            return 0;
        if (region == ir::Region::active_input)
            return 1;
        if (region == ir::Region::active_history)
            return 2;
        return {};
    }
    ShapeStatus close_row() {
        if (!open_)
            return {};
        if (auto error = append(open_->digest, open_->suffix))
            return error;
        rolling_ = open_->digest;
        open_.reset();
        return {};
    }
    std::uint64_t system_count() const noexcept {
        return system_pins_.size() + system_tail_.size();
    }
    ShapeStatus observe(ir::MessageView message, std::optional<Path> target,
                        std::variant<std::monostate, std::uint64_t, CacheDigest> prefix,
                        Parent parent = Parent::unknown) {
        if (position_ == std::numeric_limits<std::uint64_t>::max())
            return invalid_shape_request("Anthropic span position extent");
        Draft fact{std::string(message.message_id),
                   message.prompt_region,
                   message.state == ir::State::complete,
                   position_++,
                   std::move(target),
                   std::move(prefix),
                   parent};
        if (fact.target && !std::holds_alternative<std::monostate>(fact.prefix)) {
            if (auto slot = region_slot(fact.region); slot && (*slot != 2 || fact.complete))
                latest_[*slot] = fact;
        }
        if (!std::holds_alternative<std::monostate>(fact.prefix))
            last_ = fact;
        pending_.push_back(std::move(fact));
        return {};
    }

  public:
    bool raw_controls() const noexcept {
        return raw_controls_;
    }
    ShapeStatus begin() {
        if (begun_)
            return {};
        begun_ = true;
        if (!rolling_.initialize())
            return cache_digest_refused();
        return append(rolling_, "{\"messages\":[");
    }
    ShapeStatus system(ir::Json const& block, ir::MessageView message) {
        if (rows_ || !block.is_object() ||
            system_count() == std::numeric_limits<std::uint64_t>::max())
            return invalid_shape_request("Anthropic system span extent");
        raw_controls_ = raw_controls_ || block.contains("cache_control") ||
                        block.contains("prompt_cache_breakpoint");
        auto encoded = sorted_cache_json(block);
        if (auto* error = std::get_if<Failure>(&encoded))
            return std::move(*error);
        auto index = system_count();
        system_tail_.push_back(std::move(std::get<0>(encoded)));
        return observe(message, Path{Root::system, index, {}}, index, Parent::text);
    }
    ShapeStatus empty(ir::MessageView message) {
        return observe(message, {}, std::monostate{});
    }
    ShapeStatus start_row(ir::Json const& row) {
        if (auto error = close_row())
            return error;
        if (!row.is_object() || rows_ == std::numeric_limits<std::uint64_t>::max())
            return invalid_shape_request("Anthropic audit row extent");
        raw_controls_ = raw_controls_ || row.contains("cache_control") ||
                        row.contains("prompt_cache_breakpoint");
        auto content = row.find("content");
        if (content == row.end() || !content->is_array())
            return invalid_shape_request("Anthropic audit expects array row");
        auto base = rolling_;
        if (rows_)
            if (auto error = append(base, ","))
                return error;
        std::vector<std::string_view> keys;
        keys.reserve(row.size());
        for (auto it = row.begin(); it != row.end(); ++it)
            keys.push_back(it.key());
        std::sort(keys.begin(), keys.end());
        std::string before = "{", after;
        bool past = false, first = true;
        for (auto key : keys) {
            auto& out = past ? after : before;
            if (!first)
                out += ',';
            first = false;
            out += ir::Json(std::string(key)).dump();
            out += ':';
            if (key == "content") {
                before += '[';
                after += ']';
                past = true;
                continue;
            }
            auto value = sorted_cache_json(*row.find(key));
            if (auto* error = std::get_if<Failure>(&value))
                return std::move(*error);
            out += std::get<0>(value);
        }
        after += '}';
        if (auto error = append(base, before))
            return error;
        bool scoped = row.contains("clear_at") && row.at("clear_at") == "next_user_message";
        auto role = row.find("role");
        if (role == row.end())
            return invalid_shape_request("Anthropic audit row role");
        auto parent = *role == "user"        ? Parent::user
                      : *role == "assistant" ? Parent::assistant
                      : *role == "system"    ? Parent::system
                                             : Parent::unknown;
        if (parent == Parent::unknown)
            return invalid_shape_request("Anthropic audit row role");
        open_.emplace(OpenRow{rows_++, 0, base, std::move(after), {}, scoped, parent});
        return append_blocks(*content);
    }
    ShapeStatus append_blocks(ir::Json const& blocks) {
        if (!open_ || !blocks.is_array())
            return invalid_shape_request("Anthropic audit merge without row");
        auto& row = *open_;
        if (blocks.size() > std::numeric_limits<std::uint64_t>::max() - row.blocks)
            return invalid_shape_request("Anthropic audit block extent");
        for (auto const& block : blocks) {
            raw_controls_ = raw_controls_ || block.contains("cache_control") ||
                            block.contains("prompt_cache_breakpoint");
            if (row.blocks)
                if (auto error = append(row.digest, ","))
                    return error;
            if (auto error = json(row.digest, block))
                return error;
            if (!row.scoped && cacheable_block(block)) {
                auto boundary = row.digest;
                if (auto error = append(boundary, row.suffix))
                    return error;
                row.last_cacheable =
                    std::pair{Path{Root::messages, row.item, row.blocks}, boundary};
            }
            ++row.blocks;
        }
        return {};
    }
    ShapeStatus body(ir::MessageView message, bool allow_target, bool created_row) {
        if (!open_)
            return invalid_shape_request("Anthropic audit missing observed row");
        if (allow_target && open_->last_cacheable)
            return observe(message, open_->last_cacheable->first, open_->last_cacheable->second,
                           open_->parent);
        if (created_row) {
            auto full = open_->digest;
            if (auto error = append(full, open_->suffix))
                return error;
            return observe(message, {}, full);
        }
        return empty(message);
    }
    ShapeStatus freeze(WireStorage& storage) {
        // Copying a ProjectionState copies only immutable segment pins and the
        // bounded open-row/target state. Never copy the frozen draft array.
        if (!pending_.empty()) {
            auto pin = std::make_shared<Batch const>(std::move(pending_));
            if (pin->identities.size() != pin->facts.size())
                return invalid_shape_request("duplicate Anthropic span identity");
            batches_.push_back(std::move(pin));
            pending_.clear();
        }
        for (auto& value : system_tail_) {
            auto sealed = seal_bytes(storage, std::move(value));
            if (auto* error = std::get_if<Failure>(&sealed))
                return std::move(*error);
            system_pins_.push_back(std::move(std::get<0>(sealed)));
        }
        system_tail_.clear();
        return {};
    }

    // A BoundIndex is request-local and synchronous: the Book consumes
    // owning SpanFacts before the projection candidate can be moved. Root
    // parameters are small, except system text which remains as sealed pins.
    class BoundIndex {
        lease::access::shared_access<SpanAudit const> audit_;
        std::vector<std::pair<std::string, std::string>> fields_;
        std::optional<std::string> guidance_;
        std::optional<Failure> failure_;
        std::size_t id_probes_ = 0, fingerprint_probes_ = 0, regional_probes_ = 0;
        ShapeStatus write_system(SpanAudit const& audit, CacheDigest& digest, std::uint64_t count,
                                 bool guidance) const {
            if (count > audit.system_count())
                return invalid_shape_request("Anthropic system boundary extent");
            if (auto error = append(digest, "\"system\":["))
                return error;
            for (std::uint64_t i = 0; i < count; ++i) {
                if (i)
                    if (auto error = append(digest, ","))
                        return error;
                auto bytes =
                    i < audit.system_pins_.size()
                        ? audit.system_pins_[i].bytes()
                        : std::string_view(audit.system_tail_[i - audit.system_pins_.size()]);
                if (auto error = append(digest, bytes))
                    return error;
            }
            if (guidance && guidance_) {
                if (count)
                    if (auto error = append(digest, ","))
                        return error;
                if (auto error = append(digest, *guidance_))
                    return error;
            }
            return append(digest, "]");
        }
        ShapeResult<SpanFact> fact(SpanAudit const& audit, Draft const& draft) const {
            if (failure_)
                return *failure_;
            SpanFact result{draft.message_id, {},           0,
                            draft.position,   draft.target, draft.region,
                            draft.complete,   draft.parent};
            if (std::holds_alternative<std::monostate>(draft.prefix))
                return result;
            CacheDigest digest;
            bool system = std::holds_alternative<std::uint64_t>(draft.prefix), first = system;
            if (system) {
                if (!digest.initialize())
                    return cache_digest_refused();
                if (auto error = append(digest, "{"))
                    return std::move(*error);
            } else {
                digest = std::get<CacheDigest>(draft.prefix);
                if (auto error = append(digest, "]"))
                    return std::move(*error);
            }
            for (auto const& [key, value] : fields_) {
                if (!first)
                    if (auto error = append(digest, ","))
                        return std::move(*error);
                first = false;
                if (key == "system") {
                    auto count =
                        system ? std::get<std::uint64_t>(draft.prefix) + 1 : audit.system_count();
                    if (auto error = write_system(audit, digest, count, !system))
                        return std::move(*error);
                } else if (auto error = append(digest, value))
                    return std::move(*error);
            }
            if (auto error = append(digest, "}"))
                return std::move(*error);
            auto fingerprint = digest.hex();
            if (auto* error = std::get_if<Failure>(&fingerprint))
                return std::move(*error);
            result.fingerprint = std::move(std::get<0>(fingerprint));
            result.tokens = digest.token_estimate();
            return result;
        }
        Lookup lookup(SpanAudit const& audit, Draft const& draft) const {
            auto value = fact(audit, draft);
            if (auto* error = std::get_if<Failure>(&value))
                return std::move(*error);
            return Fact(std::move(std::get<0>(value)));
        }

      public:
        BoundIndex(lease::access::shared_access<SpanAudit const> audit, ir::Json const& body,
                   std::string_view guidance)
            : audit_(std::move(audit)) {
            if (!guidance.empty()) {
                auto encoded = sorted_cache_json(ir::Json{{"type", "text"}, {"text", guidance}});
                if (auto* error = std::get_if<Failure>(&encoded)) {
                    failure_ = std::move(*error);
                    return;
                }
                guidance_ = std::move(std::get<0>(encoded));
            }
            for (auto it = body.begin(); it != body.end(); ++it) {
                auto const& key = it.key();
                if (key == "messages" || key == "system" || key == "max_tokens" ||
                    key == "max_output_tokens" || key == "temperature")
                    continue;
                if (key < "messages") {
                    failure_ = invalid_shape_request("Anthropic unexpected prefix field");
                    return;
                }
                auto encoded = sorted_cache_json(*it);
                if (auto* error = std::get_if<Failure>(&encoded)) {
                    failure_ = std::move(*error);
                    return;
                }
                fields_.emplace_back(key,
                                     ir::Json(key).dump() + ":" + std::move(std::get<0>(encoded)));
            }
            if (audit_.read([](auto const& value) { return value.system_count(); }) || guidance_)
                fields_.emplace_back("system", "");
            std::sort(fields_.begin(), fields_.end(),
                      [](auto const& a, auto const& b) { return a.first < b.first; });
        }
        Lookup by_id(std::string_view id) {
            ++id_probes_;
            if (failure_)
                return *failure_;
            return audit_.read([this, id](SpanAudit const& audit) -> Lookup {
                for (auto const& draft : audit.pending_)
                    if (draft.message_id == id)
                        return lookup(audit, draft);
                for (auto const& batch : audit.batches_) {
                    auto found = batch->identities.find(id);
                    if (found != batch->identities.end())
                        return lookup(audit, batch->facts[found->second]);
                }
                return Fact{};
            });
        }
        Lookup first_fingerprint(std::string_view wanted) {
            ++fingerprint_probes_;
            if (failure_)
                return *failure_;
            // Cold missing-ID repair only. The read lease covers the entire
            // traversal, and every probe returns an owning fact.
            return audit_.read([this, wanted](SpanAudit const& audit) -> Lookup {
                auto search = [&](auto const& values) -> Lookup {
                    for (auto const& draft : values) {
                        auto value = fact(audit, draft);
                        if (auto* error = std::get_if<Failure>(&value))
                            return std::move(*error);
                        auto& span = std::get<0>(value);
                        if (span.fingerprint == wanted)
                            return Fact(std::move(span));
                    }
                    return Fact{};
                };
                for (auto const& batch : audit.batches_) {
                    auto value = search(batch->facts);
                    if (!std::holds_alternative<Fact>(value) || std::get<0>(value))
                        return value;
                }
                return search(audit.pending_);
            });
        }
        Lookup latest(ir::Region region, bool complete) {
            ++regional_probes_;
            if (failure_)
                return *failure_;
            auto slot = region_slot(region);
            if (!slot || (region == ir::Region::active_history && !complete))
                return invalid_shape_request("Anthropic unsupported regional probe");
            return audit_.read([this, slot = *slot](SpanAudit const& audit) -> Lookup {
                if (!audit.latest_[slot])
                    return Fact{};
                return lookup(audit, *audit.latest_[slot]);
            });
        }
        ShapeResult<std::uint64_t> context_tokens() const {
            if (failure_)
                return *failure_;
            return audit_.read([this](SpanAudit const& audit) -> ShapeResult<std::uint64_t> {
                if (!audit.last_)
                    return std::uint64_t{0};
                auto value = fact(audit, *audit.last_);
                if (auto* error = std::get_if<Failure>(&value))
                    return std::move(*error);
                return std::get<0>(value).tokens;
            });
        }
        std::array<std::size_t, 3> probes() const noexcept {
            return {id_probes_, fingerprint_probes_, regional_probes_};
        }
    };
};
}
