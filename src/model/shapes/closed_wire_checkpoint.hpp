#include <utility>
#pragma once
#include "../../include/pal_native/transfer.hpp"
#include "frozen_projection.hpp"
#include <set>

// Experimental: only closed object runs, without a merge seam, markers or
// continuation state. A shape must opt in and supply the compatibility key.
// Never infer eligibility from model name or from the transport chunk layout.
namespace pal::native_v1::model::shapes::closed_wire {
struct Binding {
    std::string shape, wire_generation, policy, incarnation;
    bool valid() const noexcept {
        return !blank(shape) && !blank(wire_generation) && !blank(policy) && !blank(incarnation);
    }
    ir::Json key() const {
        return ir::Json::array({shape, wire_generation, policy, incarnation});
    }
};
enum class Refusal { invalid, incompatible, storage };
using Saved = std::variant<ir::Json, Refusal>;
struct RestoredPrefix {
    WireArray input;
    ir::Json index = ir::Json::array();
};
using Restored = std::variant<RestoredPrefix, Refusal>;

// A block owns the exact comma-prefixed bytes. Offsets are exclusive byte
// ends within this block, one per complete object. No DOM for frozen items.
// Encoder receipts only. Authentication and schema version are prerequisites,
// not a general JSON validator. Check framing without reading string interiors.
inline bool valid_run(std::string_view bytes, ir::Json const* ends, bool first) noexcept {
    if (!ends->is_array() || ends->empty())
        return false;
    std::size_t pos = 0;
    for (auto value = (*ends).cbegin(); value != (*ends).cend(); ++value) {
        if (!value->is_number_unsigned())
            return false;
        auto end = value->get<std::uint64_t>();
        if (!first && (pos >= bytes.size() || bytes[pos++] != ','))
            return false;
        if (end > bytes.size() || end <= pos || end - pos < 2 || bytes[pos] != '{' ||
            bytes[end - 1] != '}')
            return false;
        pos = static_cast<std::size_t>(end);
        first = false;
    }
    return pos == bytes.size();
}

// The publisher contributes only the new leaf. Satellite facts stay outside
// the splice. The journal authenticates both rails in the same transaction.
inline Saved capture(Binding const* binding, std::string cut, std::string parent,
                     std::size_t ordinal, http::UploadChunk chunk, ir::Json ends,
                     ir::Json satellite) {
    if (!binding->valid() || blank(cut) || cut == parent ||
        (ordinal == 0 ? !parent.empty() : blank(parent)) || !chunk || !satellite.is_object())
        return Refusal::invalid;
    if (!valid_run(chunk.bytes(), &ends, ordinal == 0))
        return Refusal::invalid;
    return ir::Json{{"message_id", transfer::move(cut)},
                    {"parent", transfer::move(parent)},
                    {"ordinal", ordinal},
                    {"binding", binding->key()},
                    {"ends", transfer::move(ends)},
                    {"wire", std::string(chunk.bytes())},
                    {"satellite", transfer::move(satellite)}};
}

// Consume a detached, authenticated recovery view. The terminal identity
// comes from the outer history cut. Publish no pins on a failed join.
inline Restored restore(Binding const* binding, std::string_view cut, ir::Json turns,
                        WireStorage* storage) {
    if (!binding->valid() || blank(cut) || !turns.is_array() || turns.empty())
        return Refusal::invalid;
    auto key = binding->key();
    std::string parent;
    std::set<std::string> ids;
    RestoredPrefix candidate;
    auto* result = &candidate.input;
    result->frozen.reserve(turns.size());
    for (auto turn = turns.begin(); turn != turns.end(); ++turn) {
        auto list = turn->find("messages");
        if (list == turn->end() || !list->is_array() || list->size() != 1)
            return Refusal::invalid;
        auto* block = &list->front();
        if (!block->is_object() || block->size() != 7)
            return Refusal::invalid;
        for (auto name :
             {"message_id", "parent", "ordinal", "binding", "ends", "wire", "satellite"})
            if (!block->contains(name))
                return Refusal::invalid;
        if ((*block)["binding"] != key)
            return Refusal::incompatible;
        auto* id = &(*block)["message_id"];
        if (!id->is_string() || blank(id->get_ref<std::string const&>()) ||
            !ids.insert(id->get_ref<std::string const&>()).second || !turn->contains("turn_id") ||
            (*turn)["turn_id"] != *id || (*block)["parent"] != parent ||
            !(*block)["ordinal"].is_number_unsigned() ||
            (*block)["ordinal"] != result->frozen.size() || !(*block)["satellite"].is_object() ||
            !(*block)["wire"].is_string())
            return Refusal::invalid;
        auto* bytes = &(*block)["wire"].get_ref<std::string&>();
        auto* ends = &(*block)["ends"];
        if (!valid_run(*bytes, ends, result->frozen.empty()) ||
            ends->size() > std::numeric_limits<std::size_t>::max() - result->frozen_items)
            return Refusal::invalid;
        auto pin = storage->seal(std::exchange(*bytes, {}));
        if (!pin)
            return Refusal::storage;
        result->frozen.push_back(transfer::move(pin));
        result->frozen_items += ends->size();
        parent.assign(id->get<std::string>());
        block->erase("wire");
        candidate.index.push_back(std::exchange(*block, {}));
    }
    if (parent != cut)
        return Refusal::invalid;
    return candidate;
}
}
