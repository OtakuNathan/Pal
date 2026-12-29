#pragma once
#include <utility>
#include "../../include/pal_native/transfer.hpp"
#include "anthropic_cache_book.hpp"
#include "marker_digest.hpp"
#include "frozen_projection.hpp"
#include <memory>

namespace pal::native_v1::model::shapes::anthropic_cache {

inline bool cacheable_block(ir::Json const* value) noexcept {
    if (!value->is_object())
        return false;
    auto type = value->find("type");
    return type != value->end() && (*type == "text" || *type == "image" || *type == "document" ||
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
        static auto index(std::vector<Draft> const* values) {
            std::map<std::string, std::size_t, std::less<>> result;
            for (std::size_t i = 0; i < values->size(); ++i)
                result.emplace((*values)[i].message_id, i);
            return result;
        }
        explicit Batch(std::vector<Draft> values)
            : facts(transfer::move(values)), identities(index(&facts)) {}
    };
    // Shared immutable snapshots are local to this shape image and owner loop;
    // no image-local control block crosses the endpoint or Portal boundary.
    std::vector<flux_foundry::lite_ptr<Batch const>> batches_;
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
    static ShapeStatus append(CacheDigest* digest, std::string_view bytes) noexcept {
        return digest->append(bytes) ? ShapeStatus{} : ShapeStatus(cache_digest_refused());
    }
    static ShapeStatus json(CacheDigest* digest, ir::Json const* value) {
        auto encoded = sorted_cache_json(value);
        if (std::holds_alternative<Failure>(encoded))
            return std::get<Failure>(transfer::move(encoded));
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
        if (auto error = append(&open_->digest, open_->suffix))
            return error;
        rolling_.restore(&open_->digest);
        open_.reset();
        return {};
    }
    std::uint64_t system_count() const noexcept {
        return system_pins_.size() + system_tail_.size();
    }
    ShapeStatus observe(ir::MessageView message, std::optional<Path> target,
                        std::variant<std::monostate, std::uint64_t, CacheDigest> prefix,
                        Parent parent) {
        if (position_ == std::numeric_limits<std::uint64_t>::max())
            return invalid_shape_request("Anthropic span position extent");
        Draft fact{std::string(message.message_id),
                   message.prompt_region,
                   message.state == ir::State::complete,
                   position_++,
                   transfer::move(target),
                   transfer::move(prefix),
                   parent};
        if (fact.target && !std::holds_alternative<std::monostate>(fact.prefix)) {
            if (auto slot = region_slot(fact.region); slot && (*slot != 2 || fact.complete))
                latest_[*slot].emplace(fact);
        }
        if (!std::holds_alternative<std::monostate>(fact.prefix))
            last_.emplace(fact);
        pending_.push_back(transfer::move(fact));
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
        return append(&rolling_, "{\"messages\":[");
    }
    ShapeStatus system(ir::Json const* block, ir::MessageView message) {
        if (rows_ || !block->is_object() ||
            system_count() == std::numeric_limits<std::uint64_t>::max())
            return invalid_shape_request("Anthropic system span extent");
        raw_controls_ = raw_controls_ || block->contains("cache_control") ||
                        block->contains("prompt_cache_breakpoint");
        auto encoded = sorted_cache_json(block);
        if (std::holds_alternative<Failure>(encoded))
            return std::get<Failure>(transfer::move(encoded));
        auto index = system_count();
        system_tail_.push_back(std::get<0>(transfer::move(encoded)));
        return observe(message, Path{Root::system, index, {}}, index, Parent::text);
    }
    ShapeStatus empty(ir::MessageView message) {
        return observe(message, {}, std::monostate{}, Parent::unknown);
    }
    ShapeStatus start_row(ir::Json const* row) {
        if (auto error = close_row())
            return error;
        if (!row->is_object() || rows_ == std::numeric_limits<std::uint64_t>::max())
            return invalid_shape_request("Anthropic audit row extent");
        raw_controls_ = raw_controls_ || row->contains("cache_control") ||
                        row->contains("prompt_cache_breakpoint");
        auto content = row->find("content");
        if (content == row->end() || !content->is_array())
            return invalid_shape_request("Anthropic audit expects array row");
        auto base = rolling_;
        if (rows_)
            if (!base.append(","))
                return cache_digest_refused();
        auto split = CanonicalRow::split(row);
        if (std::holds_alternative<Failure>(split))
            return std::get<Failure>(transfer::move(split));
        auto fields = std::get<CanonicalRow>(transfer::move(split));
        fields.before += '[';
        fields.after.insert(0, 1, ']');
        if (!base.append(fields.before))
            return cache_digest_refused();
        bool scoped = row->contains("clear_at") && row->at("clear_at") == "next_user_message";
        auto role = row->find("role");
        if (role == row->end())
            return invalid_shape_request("Anthropic audit row role");
        auto parent = *role == "user"        ? Parent::user
                      : *role == "assistant" ? Parent::assistant
                      : *role == "system"    ? Parent::system
                                             : Parent::unknown;
        if (parent == Parent::unknown)
            return invalid_shape_request("Anthropic audit row role");
        open_.emplace(OpenRow{rows_++, 0, base, transfer::move(fields).after, {}, scoped, parent});
        return append_blocks(&*content);
    }
    ShapeStatus append_blocks(ir::Json const* blocks) {
        if (!open_ || !blocks->is_array())
            return invalid_shape_request("Anthropic audit merge without row");
        auto* row = &*open_;
        if (blocks->size() > std::numeric_limits<std::uint64_t>::max() - row->blocks)
            return invalid_shape_request("Anthropic audit block extent");
        for (auto block = (*blocks).cbegin(); block != (*blocks).cend(); ++block) {
            raw_controls_ = raw_controls_ || block->contains("cache_control") ||
                            block->contains("prompt_cache_breakpoint");
            if (row->blocks)
                if (auto error = append(&row->digest, ","))
                    return error;
            if (auto error = json(&row->digest, &*block))
                return error;
            if (!row->scoped && cacheable_block(&*block)) {
                auto boundary = row->digest;
                if (!boundary.append(row->suffix))
                    return cache_digest_refused();
                row->last_cacheable.emplace(
                    std::pair{Path{Root::messages, row->item, row->blocks}, boundary});
            }
            ++row->blocks;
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
            if (!full.append(open_->suffix))
                return cache_digest_refused();
            return observe(message, {}, full, Parent::unknown);
        }
        return empty(message);
    }
    ShapeStatus freeze(WireStorage* storage) {
        // Copying a ProjectionState copies only immutable segment pins and the
        // bounded open-row/target state. Never copy the frozen draft array.
        if (!pending_.empty()) {
            auto pin = flux_foundry::make_lite_ptr<Batch const>(std::exchange(pending_, {}));
            if (!pin)
                return failure(FailureKind::unavailable, Extent::not_submitted,
                               "Anthropic span pin allocation refused");
            if (pin->identities.size() != pin->facts.size())
                return invalid_shape_request("duplicate Anthropic span identity");
            batches_.push_back(transfer::move(pin));
            pending_.clear();
        }
        for (auto value = system_tail_.begin(); value != system_tail_.end(); ++value) {
            auto sealed = seal_bytes(storage, std::exchange(*value, {}));
            if (std::holds_alternative<Failure>(sealed))
                return std::get<Failure>(transfer::move(sealed));
            system_pins_.push_back(std::get<0>(transfer::move(sealed)));
        }
        system_tail_.clear();
        return {};
    }

    // A BoundIndex is request-local and synchronous: the Book consumes
    // owning SpanFacts before the projection candidate can be moved. Root
    // parameters are small, except system text which remains as sealed pins.
    class BoundIndex {
        friend class SpanAudit;
        lease::access::shared_access<SpanAudit const> audit_;
        std::vector<std::pair<std::string, std::string>> fields_;
        std::optional<std::string> guidance_;
        std::optional<Failure> failure_;
        std::size_t id_probes_ = 0, fingerprint_probes_ = 0, regional_probes_ = 0;
        bool write_system(SpanAudit const* audit, CacheDigest* digest, std::uint64_t count,
                          bool guidance) const {
            if (!digest->append("\"system\":["))
                return false;
            for (std::uint64_t i = 0; i < count; ++i) {
                if (i)
                    if (!digest->append(","))
                        return false;
                auto bytes =
                    i < audit->system_pins_.size()
                        ? audit->system_pins_[i].bytes()
                        : std::string_view(audit->system_tail_[i - audit->system_pins_.size()]);
                if (!digest->append(bytes))
                    return false;
            }
            if (guidance && guidance_) {
                if (count)
                    if (!digest->append(","))
                        return false;
                if (!digest->append(*guidance_))
                    return false;
            }
            return digest->append("]");
        }
        ShapeResult<SpanFact> fact(SpanAudit const* audit, Draft const* draft) const {
            if (failure_)
                return *failure_;
            SpanFact result{
                draft->message_id, {},           0, draft->position, draft->target, draft->region,
                draft->complete,   draft->parent};
            if (std::holds_alternative<std::monostate>(draft->prefix))
                return result;
            bool system = std::holds_alternative<std::uint64_t>(draft->prefix), first = system;
            auto digest = system ? CacheDigest{} : std::get<CacheDigest>(draft->prefix);
            if (system) {
                if (!digest.initialize())
                    return cache_digest_refused();
                if (!digest.append("{"))
                    return cache_digest_refused();
            } else {

                if (!digest.append("]"))
                    return cache_digest_refused();
            }
            for (auto field = fields_.begin(); field != fields_.end(); ++field) {
                if (!first)
                    if (!digest.append(","))
                        return cache_digest_refused();
                first = false;
                if (field->first == "system") {
                    auto count =
                        system ? std::get<std::uint64_t>(draft->prefix) + 1 : audit->system_count();
                    if (count > audit->system_count())
                        return invalid_shape_request("Anthropic system boundary extent");
                    if (!write_system(audit, &digest, count, !system))
                        return cache_digest_refused();
                } else if (!digest.append(field->second))
                    return cache_digest_refused();
            }
            if (!digest.append("}"))
                return cache_digest_refused();
            auto fingerprint = digest.hex();
            if (std::holds_alternative<Failure>(fingerprint))
                return std::get<Failure>(transfer::move(fingerprint));
            result.fingerprint.assign(std::get<0>(transfer::move(fingerprint)));
            result.tokens = digest.token_estimate();
            return result;
        }
        Lookup lookup(SpanAudit const* audit, Draft const* draft) const {
            auto value = fact(audit, draft);
            if (std::holds_alternative<Failure>(value))
                return std::get<Failure>(transfer::move(value));
            return Fact(std::get<0>(transfer::move(value)));
        }

      public:
        BoundIndex(lease::access::shared_access<SpanAudit const> audit, ir::Json const* body,
                   std::string_view guidance)
            : audit_(transfer::move(audit)) {
            if (!guidance.empty()) {
                ir::Json guidance_block = {{"type", "text"}, {"text", guidance}};
                auto encoded = sorted_cache_json(&guidance_block);
                if (std::holds_alternative<Failure>(encoded)) {
                    failure_.emplace(std::get<Failure>(transfer::move(encoded)));
                    return;
                }
                guidance_.emplace(std::get<0>(transfer::move(encoded)));
            }
            for (auto it = body->begin(); it != body->end(); ++it) {
                auto const* key = &it.key();
                if (*key == "messages" || *key == "system" || *key == "max_tokens" ||
                    *key == "max_output_tokens" || *key == "temperature")
                    continue;
                if (*key < "messages") {
                    failure_.emplace(invalid_shape_request("Anthropic unexpected prefix field"));
                    return;
                }
                auto encoded = sorted_cache_json(&*it);
                if (std::holds_alternative<Failure>(encoded)) {
                    failure_.emplace(std::get<Failure>(transfer::move(encoded)));
                    return;
                }
                fields_.emplace_back(*key, ir::Json(*key).dump() + ":" +
                                               std::get<0>(transfer::move(encoded)));
            }
            if (audit_->system_count() || guidance_)
                fields_.emplace_back("system", "");
            std::ranges::sort(fields_, {}, &decltype(fields_)::value_type::first);
        }
        Lookup by_id(std::string_view id) {
            ++id_probes_;
            if (failure_)
                return *failure_;
            return audit_->by_id(this, id);
        }
        Lookup first_fingerprint(std::string_view wanted) {
            ++fingerprint_probes_;
            if (failure_)
                return *failure_;
            return audit_->first_fingerprint(this, wanted);
        }
        Lookup latest(ir::Region region, bool complete) {
            ++regional_probes_;
            if (failure_)
                return *failure_;
            auto slot = region_slot(region);
            if (!slot || (region == ir::Region::active_history && !complete))
                return invalid_shape_request("Anthropic unsupported regional probe");
            return audit_->latest(this, *slot);
        }
        ShapeResult<std::uint64_t> context_tokens() const {
            if (failure_)
                return *failure_;
            return audit_->context_tokens(this);
        }
        std::array<std::size_t, 3> probes() const noexcept {
            return {id_probes_, fingerprint_probes_, regional_probes_};
        }
    };

  private:
    Lookup by_id(BoundIndex const* index, std::string_view id) const {
        for (auto draft = pending_.cbegin(); draft != pending_.cend(); ++draft)
            if (draft->message_id == id)
                return index->lookup(this, &*draft);
        for (auto batch = batches_.cbegin(); batch != batches_.cend(); ++batch) {
            auto found = (*batch)->identities.find(id);
            if (found != (*batch)->identities.end())
                return index->lookup(this, &(*batch)->facts[found->second]);
        }
        return Fact{};
    }
    // Cold missing-ID repair only. The read lease covers the entire traversal,
    // and every probe returns an owning fact.
    Lookup search(BoundIndex const* index, std::string_view wanted,
                  std::span<Draft const> values) const {
        for (auto draft = values.begin(); draft != values.end(); ++draft) {
            auto value = index->fact(this, &*draft);
            if (std::holds_alternative<Failure>(value))
                return std::get<Failure>(transfer::move(value));
            if (std::get<0>(value).fingerprint == wanted)
                return Fact(std::get<0>(transfer::move(value)));
        }
        return Fact{};
    }
    Lookup first_fingerprint(BoundIndex const* index, std::string_view wanted) const {
        for (auto batch = batches_.cbegin(); batch != batches_.cend(); ++batch) {
            auto value = search(index, wanted, (*batch)->facts);
            if (!std::holds_alternative<Fact>(value) || std::get<0>(value))
                return value;
        }
        return search(index, wanted, pending_);
    }
    Lookup latest(BoundIndex const* index, std::size_t slot) const {
        if (!latest_[slot])
            return Fact{};
        return index->lookup(this, &*latest_[slot]);
    }
    ShapeResult<std::uint64_t> context_tokens(BoundIndex const* index) const {
        if (!last_)
            return std::uint64_t{0};
        auto value = index->fact(this, &*last_);
        if (std::holds_alternative<Failure>(value))
            return std::get<Failure>(transfer::move(value));
        return std::get<0>(value).tokens;
    }
};
}
