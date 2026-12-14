#pragma once
#include "anthropic_span_audit.hpp"

namespace pal::native_v1::model::shapes::anthropic_cache {

struct WireSite {
    Path path;
    http::UploadChunk source;
    std::size_t begin, end;
    bool replace;
};
class WireSites {
    struct SiteBatch {
        const std::map<Path, WireSite> sites;
        explicit SiteBatch(std::map<Path, WireSite> value) : sites(std::move(value)) {}
    };
    std::vector<std::shared_ptr<SiteBatch const>> batches_;
    class Writer {
        struct PendingSite {
            Path path;
            std::size_t begin, end;
            bool replace;
        };
        lease::access::exclusive_access<WireStorage> storage_;
        lease::access::exclusive_access<std::vector<http::UploadChunk>> chunks_;
        lease::access::exclusive_access<std::vector<std::shared_ptr<SiteBatch const>>> batches_;
        std::string bytes_;
        std::vector<PendingSite> pending_;

      public:
        Writer(
            lease::access::exclusive_access<WireStorage> storage,
            lease::access::exclusive_access<std::vector<http::UploadChunk>> chunks,
            lease::access::exclusive_access<std::vector<std::shared_ptr<SiteBatch const>>> batches)
            : storage_(std::move(storage)), chunks_(std::move(chunks)),
              batches_(std::move(batches)) {}
        void text(std::string_view value) {
            bytes_ += value;
        }
        ShapeStatus json(ir::Json const& value) {
            auto encoded = dump_wire(value);
            if (auto* error = std::get_if<Failure>(&encoded))
                return std::move(*error);
            bytes_ += std::get<0>(encoded);
            return {};
        }
        ShapeStatus flush() {
            if (bytes_.empty())
                return pending_.empty()
                           ? ShapeStatus{}
                           : ShapeStatus(invalid_shape_request("Anthropic empty wire site"));
            auto sealed = storage_.write([bytes = std::move(bytes_)](WireStorage& storage) mutable {
                return seal_bytes(storage, std::move(bytes));
            });
            if (auto* error = std::get_if<Failure>(&sealed))
                return std::move(*error);
            auto pin = std::move(std::get<0>(sealed));
            if (!pending_.empty()) {
                std::map<Path, WireSite> sites;
                for (auto const& site : pending_) {
                    if (site.begin > site.end || site.end >= pin.bytes().size())
                        return invalid_shape_request("Anthropic wire site extent");
                    if (!sites
                             .emplace(site.path,
                                      WireSite{site.path, pin, site.begin, site.end, site.replace})
                             .second)
                        return invalid_shape_request("duplicate Anthropic wire site");
                }
                auto batch = std::make_shared<SiteBatch const>(std::move(sites));
                batches_.write([batch = std::move(batch)](auto& values) mutable {
                    values.push_back(std::move(batch));
                });
            }
            chunks_.write(
                [pin = std::move(pin)](auto& values) mutable { values.push_back(std::move(pin)); });
            bytes_.clear();
            pending_.clear();
            return {};
        }
        ShapeStatus existing(std::span<http::UploadChunk const> chunks) {
            if (chunks.empty())
                return {};
            if (auto error = flush())
                return error;
            chunks_.write([chunks](auto& values) {
                values.insert(values.end(), chunks.begin(), chunks.end());
            });
            return {};
        }
        ShapeStatus block(ir::Json const& block, Path path, bool allow = true) {
            if (!allow || !cacheable_block(block))
                return json(block);
            if (auto error = validate_wire_json(block))
                return request_ir_failure(*error);
            text("{");
            bool first = true, found = false;
            for (auto it = block.begin(); it != block.end(); ++it) {
                if (!first)
                    text(",");
                first = false;
                if (auto error = json(ir::Json(it.key())))
                    return error;
                text(":");
                auto start = bytes_.size();
                if (auto error = json(*it))
                    return error;
                if (it.key() == "cache_control") {
                    pending_.push_back({path, start, bytes_.size(), true});
                    found = true;
                }
            }
            if (!found)
                pending_.push_back({path, bytes_.size(), bytes_.size(), false});
            text("}");
            return {};
        }
        ShapeStatus row(ir::Json const& row, std::uint64_t item, ItemSeam const* seam) {
            if (!row.is_object())
                return invalid_shape_request("Anthropic wire row type");
            text("{");
            bool first = true;
            bool allow = !(row.contains("clear_at") && row.at("clear_at") == "next_user_message");
            for (auto it = row.begin(); it != row.end(); ++it) {
                if (!first)
                    text(",");
                first = false;
                if (auto error = json(ir::Json(it.key())))
                    return error;
                text(":");
                if (it.key() != "content" || !it->is_array()) {
                    if (it.key() == "content" && seam)
                        return invalid_shape_request("Anthropic wire seam content type");
                    if (auto error = json(*it))
                        return error;
                    continue;
                }
                text("[");
                std::size_t prefix = 0;
                if (seam) {
                    if (seam->kind != SpliceKind::array)
                        return invalid_shape_request("Anthropic wire seam kind");
                    prefix = seam->blocks;
                    if (auto error = existing(seam->frozen))
                        return error;
                }
                if (it->size() > std::numeric_limits<std::size_t>::max() - prefix)
                    return invalid_shape_request("Anthropic wire block extent");
                for (std::size_t i = 0; i < it->size(); ++i) {
                    if (prefix || i)
                        text(",");
                    if (auto error = block((*it)[i], Path{Root::messages, item, prefix + i}, allow))
                        return error;
                }
                text("]");
            }
            text("}");
            return {};
        }
    };
    std::optional<WireSite> find(Path const& path) const {
        for (auto it = batches_.rbegin(); it != batches_.rend(); ++it) {
            auto found = (*it)->sites.find(path);
            if (found != (*it)->sites.end())
                return found->second;
        }
        return {};
    }
    struct Patch {
        WireSite site;
        http::UploadChunk value;
    };
    static ShapeStatus patch(std::vector<http::UploadChunk>& pins, std::span<Patch const> patches) {
        if (patches.empty())
            return {};
        std::vector<http::UploadChunk> output;
        output.reserve(pins.size() + patches.size() * 2);
        std::size_t applied = 0;
        for (auto const& source : pins) {
            std::array<Patch const*, 4> edits{};
            std::size_t count = 0;
            for (auto const& edit : patches)
                if (edit.site.source == source) {
                    if (count == edits.size())
                        return invalid_shape_request("Anthropic patch capacity");
                    edits[count++] = &edit;
                }
            if (!count) {
                output.push_back(source);
                continue;
            }
            for (std::size_t i = 1; i < count; ++i)
                for (auto j = i; j > 0 && edits[j]->site.begin < edits[j - 1]->site.begin; --j)
                    std::swap(edits[j], edits[j - 1]);
            std::size_t offset = 0;
            for (std::size_t i = 0; i < count; ++i) {
                auto const& edit = *edits[i];
                if (edit.site.begin < offset || edit.site.end < edit.site.begin ||
                    edit.site.end > source.bytes().size() || !edit.value)
                    return invalid_shape_request("Anthropic wire edit extent");
                if (edit.site.begin > offset) {
                    auto slice = source.slice(offset, edit.site.begin - offset);
                    if (!slice)
                        return invalid_shape_request("Anthropic wire edit prefix");
                    output.push_back(std::move(*slice));
                }
                output.push_back(edit.value);
                offset = edit.site.end;
                ++applied;
            }
            if (offset < source.bytes().size()) {
                auto slice = source.slice(offset, source.bytes().size() - offset);
                if (!slice)
                    return invalid_shape_request("Anthropic wire edit suffix");
                output.push_back(std::move(*slice));
            }
        }
        if (applied != patches.size())
            return invalid_shape_request("Anthropic frozen wire site changed");
        pins = std::move(output);
        return {};
    }
    static ir::Json control(Ttl ttl) {
        return {{"type", "ephemeral"}, {"ttl", ttl == Ttl::hour ? "1h" : "5m"}};
    }

  public:
    ShapeStatus freeze(WireArray& lane, Root root, WireStorage& storage) {
        if (!lane.tail.is_array())
            return invalid_shape_request("Anthropic wire lane type");
        auto count = lane.tail.size() - (root == Root::messages && !lane.tail.empty() ? 1 : 0);
        if (count > std::numeric_limits<std::size_t>::max() - lane.frozen_items)
            return invalid_shape_request("Anthropic wire lane extent");
        if (count) {
            Writer writer(lease::access::make_rw(storage), lease::access::make_rw(lane.frozen),
                          lease::access::make_rw(batches_));
            for (std::size_t i = 0; i < count; ++i) {
                if (lane.frozen_items || i)
                    writer.text(",");
                if (root == Root::system) {
                    if (auto error =
                            writer.block(lane.tail[i], Path{root, lane.frozen_items + i, {}}))
                        return error;
                } else if (auto error = writer.row(lane.tail[i], lane.frozen_items + i,
                                                   i == 0 && lane.seam ? &*lane.seam : nullptr))
                    return error;
            }
            if (auto error = writer.flush())
                return error;
            lane.frozen_items += count;
            lane.seam.reset();
        }
        if (root == Root::system || lane.tail.empty()) {
            lane.tail = ir::Json::array();
            lane.seam.reset();
            return {};
        }
        auto last = std::move(lane.tail.back());
        lane.tail = ir::Json::array();
        auto content = last.find("content");
        if (content != last.end() && content->is_array()) {
            if (!lane.seam)
                lane.seam.emplace(ItemSeam{SpliceKind::array, {}, 0, false, {}});
            if (lane.seam->kind != SpliceKind::array ||
                content->size() > std::numeric_limits<std::size_t>::max() - lane.seam->blocks)
                return invalid_shape_request("Anthropic wire seam extent");
            Writer writer(lease::access::make_rw(storage),
                          lease::access::make_rw(lane.seam->frozen),
                          lease::access::make_rw(batches_));
            bool allow = !(last.contains("clear_at") && last.at("clear_at") == "next_user_message");
            for (std::size_t i = 0; i < content->size(); ++i) {
                if (lane.seam->blocks || i)
                    writer.text(",");
                if (auto error = writer.block(
                        (*content)[i],
                        Path{Root::messages, lane.frozen_items, lane.seam->blocks + i}, allow))
                    return error;
            }
            if (auto error = writer.flush())
                return error;
            lane.seam->blocks += content->size();
            *content = ir::Json::array();
        }
        lane.tail.push_back(std::move(last));
        return {};
    }
    // A selected path either mutates its local unsealed block, or overlays
    // one exact immutable byte range. Raw existing cache_control is replaced
    // at its original value position, never duplicated or silently stripped.
    ShapeStatus apply(WireArray& lane, Root root, std::span<std::pair<Path, Ttl> const> selected,
                      WireStorage* storage) const {
        std::vector<Patch> closed, seam;
        std::array<http::UploadChunk, 4> fragments;
        auto fragment = [&](Ttl ttl, bool replace) -> ShapeResult<http::UploadChunk> {
            if (!storage)
                return invalid_shape_request("Anthropic marker requires resident storage");
            auto index = static_cast<std::size_t>(ttl) * 2 + replace;
            if (!fragments[index]) {
                auto bytes = control(ttl).dump();
                if (!replace)
                    bytes = ",\"cache_control\":" + bytes;
                auto sealed = seal_bytes(*storage, std::move(bytes));
                if (auto* error = std::get_if<Failure>(&sealed))
                    return std::move(*error);
                fragments[index] = std::move(std::get<0>(sealed));
            }
            return fragments[index];
        };
        for (auto const& [path, ttl] : selected) {
            if (path.root != root)
                continue;
            bool frozen = path.item < lane.frozen_items;
            bool in_seam = !frozen && root == Root::messages && path.item == lane.frozen_items &&
                           lane.seam && path.block && *path.block < lane.seam->blocks;
            if (frozen || in_seam) {
                auto site = find(path);
                if (!site)
                    return invalid_shape_request("Anthropic frozen marker site missing");
                auto value = fragment(ttl, site->replace);
                if (auto* error = std::get_if<Failure>(&value))
                    return std::move(*error);
                (in_seam ? seam : closed)
                    .push_back({std::move(*site), std::move(std::get<0>(value))});
                continue;
            }
            auto index = path.item - lane.frozen_items;
            if (index >= lane.tail.size())
                return invalid_shape_request("Anthropic local marker row extent");
            ir::Json* target = &lane.tail[index];
            if (root == Root::messages) {
                if (!path.block || !target->is_object() || !target->contains("content") ||
                    !target->at("content").is_array())
                    return invalid_shape_request("Anthropic local marker block type");
                auto prefix = index == 0 && lane.seam ? lane.seam->blocks : 0;
                if (*path.block < prefix || *path.block - prefix >= target->at("content").size())
                    return invalid_shape_request("Anthropic local marker block extent");
                target = &target->at("content")[*path.block - prefix];
            }
            if (!cacheable_block(*target))
                return invalid_shape_request("Anthropic local marker target");
            (*target)["cache_control"] = control(ttl);
        }
        if (auto error = patch(lane.frozen, closed))
            return error;
        if (!seam.empty()) {
            if (!lane.seam)
                return invalid_shape_request("Anthropic marker seam lost");
            if (auto error = patch(lane.seam->frozen, seam))
                return error;
        }
        return {};
    }
};
}
