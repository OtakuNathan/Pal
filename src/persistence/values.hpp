#pragma once
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "format.hpp"
#include "../include/pal_native/utf8_validate.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <set>

namespace pal::native_v1::persistence {
using Json = nlohmann::ordered_json;
inline bool semantic_equal(Json const* a, Json const* b) noexcept {
    if (a->is_object() && b->is_object()) {
        if (a->size() != b->size())
            return false;
        for (auto it = a->begin(); it != a->end(); ++it) {
            auto found = b->find(it.key());
            if (found == b->end() || !semantic_equal(&it.value(), &*found))
                return false;
        }
        return true;
    }
    if (a->is_array() && b->is_array()) {
        if (a->size() != b->size())
            return false;
        for (std::size_t i = 0; i < a->size(); ++i)
            if (!semantic_equal(&(*a)[i], &(*b)[i]))
                return false;
        return true;
    }
    return *a == *b;
}
using utf8::valid_utf8;
inline bool plain_json_impl(Json const* v, unsigned depth, std::size_t* nodes) {
    if (depth > 128 || ++(*nodes) > max_nodes || v->is_discarded() || v->is_binary())
        return false;
    if (v->is_number_float() && !std::isfinite(v->get<double>()))
        return false;
    if (v->is_string() && !valid_utf8(v->get_ref<std::string const&>()))
        return false;
    if (v->is_object() || v->is_array()) {
        if (depth >= 128)
            return false;
        for (auto it = v->begin(); it != v->end(); ++it) {
            if (v->is_object() && !valid_utf8(it.key()))
                return false;
            if (!plain_json_impl(&it.value(), depth + 1, nodes))
                return false;
        }
    }
    return true;
}
inline bool plain_json(Json const* v) {
    std::size_t nodes = 0;
    return plain_json_impl(v, 0, &nodes);
}
// Use the library's MessagePack lexer, but bound the DOM construction
// before descending into nesting and reject duplicate keys, binary values,
// invalid UTF-8 and nonfinite numbers without a throwing parser path.
template <class Value = Json> class ValueReader {
    using Json = Value;
    struct Frame {
        Json value;
        std::optional<std::string> key;
    };
    std::vector<Frame> stack_;
    std::optional<Json> value_;
    std::size_t nodes_ = 0;
    bool add(Json v) {
        if (++nodes_ > max_nodes)
            return false;
        if (stack_.empty()) {
            if (value_)
                return false;
            value_.emplace(transfer::move(v));
            return true;
        }
        auto* frame = &stack_.back();
        if (frame->value.is_array()) {
            frame->value.push_back(transfer::move(v));
            return true;
        }
        if (!frame->key)
            return false;
        frame->value.emplace(std::exchange(*frame->key, {}), transfer::move(v));
        frame->key.reset();
        return true;
    }
    template <class Members> bool start(Members members, std::size_t elements) {
        if (stack_.size() >= 128 || elements > max_nodes)
            return false;
        // MessagePack announces the length before any members arrive. Reserve
        // small frames once without trusting a large length in a truncated input.
        if constexpr (requires { members.reserve(elements); }) {
            constexpr std::size_t initial_members = 16;
            members.reserve(std::min(elements, initial_members));
        }
        stack_.push_back({Json(transfer::move(members)), {}});
        return true;
    }
    bool end(bool object) {
        if (stack_.empty() || stack_.back().value.is_object() != object || stack_.back().key)
            return false;
        auto value = std::exchange(stack_.back().value, {});
        stack_.pop_back();
        return add(transfer::move(value));
    }

  public:
    bool null() {
        return add(nullptr);
    }
    bool boolean(bool v) {
        return add(v);
    }
    bool number_integer(typename Json::number_integer_t v) {
        return add(v);
    }
    bool number_unsigned(typename Json::number_unsigned_t v) {
        return add(v);
    }
    bool number_float(typename Json::number_float_t v, std::string_view) {
        return std::isfinite(v) && add(v);
    }
    bool string(std::string_view v) {
        return valid_utf8(v) && add(v);
    }
    bool binary(std::span<std::uint8_t const>) {
        return false;
    }
    bool start_object(std::size_t elements) {
        return start(typename Json::object_t{}, elements);
    }
    bool key(std::string_view v) {
        if (stack_.empty() || !stack_.back().value.is_object() || stack_.back().key ||
            !valid_utf8(v) || stack_.back().value.contains(v))
            return false;
        stack_.back().key.emplace(v);
        return true;
    }
    bool end_object() {
        return end(true);
    }
    bool start_array(std::size_t elements) {
        return start(typename Json::array_t{}, elements);
    }
    bool end_array() {
        return end(false);
    }
    template <class Error> bool parse_error(std::size_t, std::string_view, Error) {
        return false;
    }
    Outcome<Json> finish() {
        return value_ && stack_.empty() ? Outcome<Json>{{}, std::exchange(*value_, {})}
                                        : Outcome<Json>{{Code::invalid}};
    }
};
template <class Value = Json> inline Outcome<Value> decode_value(Bytes input) {
    if (input.empty() || input.size() > max_record)
        return {{Code::invalid}};
    ValueReader<Value> reader;
    bool ok = Value::sax_parse(input, &reader, Value::input_format_t::msgpack, true);
    OPENSSL_cleanse(input.data(), input.size());
    return ok ? reader.finish() : Outcome<Value>{{Code::invalid}};
}
// Encode into an independent output buffer. The JSON owner never escapes
// this call; callers with a transient value need not retain it after packing.
inline Code pack_snapshot(Json const* source, Bytes* output) {
    if (!plain_json(source))
        return Code::invalid;
    Json::to_msgpack(*source, *output);
    return output->empty() || output->size() > max_record ? Code::overflow : Code::ok;
}
inline Outcome<Bytes> encode_snapshot(Json const* value) {
    Bytes bytes;
    auto code = pack_snapshot(value, &bytes);
    if (code != Code::ok)
        return {{code}};
    return {{}, transfer::move(bytes)};
}
inline Outcome<Bytes> encode_value(Json value) {
    Bytes bytes;
    auto code = pack_snapshot(&value, &bytes);
    if (code != Code::ok)
        return {{code}};
    return {{}, transfer::move(bytes)};
}
inline bool nonempty(Json const* object, std::string_view name) {
    auto found = object->find(name);
    return found != object->end() && found->is_string() &&
           !found->get_ref<std::string const&>().empty() &&
           found->get_ref<std::string const&>().find_first_not_of(" \t\r\n") != std::string::npos;
}
// Snapshot identities have always rejected blank strings at the Python
// edge, including Unicode whitespace. Preserve that cold disk contract
// when the journal becomes the sole validation authority.
inline bool snapshot_identity_text(std::string_view text) noexcept {
    while (!text.empty()) {
        auto first = static_cast<unsigned char>(text.front());
        if ((first >= 0x09 && first <= 0x0d) || (first >= 0x1c && first <= 0x20)) {
            text.remove_prefix(1);
            continue;
        }
        if (text.starts_with("\xc2\x85") || text.starts_with("\xc2\xa0")) {
            text.remove_prefix(2);
            continue;
        }
        if (text.size() >= 3) {
            auto second = static_cast<unsigned char>(text[1]),
                 third = static_cast<unsigned char>(text[2]);
            if ((first == 0xe1 && second == 0x9a && third == 0x80) ||
                (first == 0xe2 && second == 0x80 &&
                 ((third >= 0x80 && third <= 0x8a) || third == 0xa8 || third == 0xa9 ||
                  third == 0xaf)) ||
                (first == 0xe2 && second == 0x81 && third == 0x9f) ||
                (first == 0xe3 && second == 0x80 && third == 0x80)) {
                text.remove_prefix(3);
                continue;
            }
        }
        return true;
    }
    return false;
}
inline bool unsigned_number(Json const* value) {
    return value->is_number_unsigned() ||
           (value->is_number_integer() && value->get<std::int64_t>() >= 0);
}
inline bool identity(Json const* value, bool indexed) {
    if (!value->is_object() || value->size() != (indexed ? 7 : 8))
        return false;
    for (auto name : {"schema_version", "logical_coroutine_id", "workflow_id", "stage_key",
                      "runtime_spec_hash"}) {
        auto found = value->find(name);
        if (found == value->end() || !found->is_string() ||
            !snapshot_identity_text(found->get_ref<std::string const&>()))
            return false;
    }
    auto fence = value->find("producer_fencing_token"), modules = value->find("modules");
    if (fence == value->end() || !unsigned_number(&*fence) || fence->get<std::uint64_t>() == 0 ||
        modules == value->end() || !modules->is_object() || (*value)["schema_version"] != "1" ||
        (*value)["logical_coroutine_id"] != "pal:resident")
        return false;
    if (!indexed) {
        auto seq = value->find("sequence");
        if (seq == value->end() || !unsigned_number(&*seq))
            return false;
    }
    return true;
}
template <class J> inline J* memory_payload(J* value) {
    auto modules = value->find("modules");
    if (modules == value->end() || !modules->is_object())
        return nullptr;
    auto memory = modules->find("memory");
    if (memory == modules->end())
        return nullptr;
    auto payload = memory->find("payload");
    return payload != memory->end() && payload->is_object() ? std::addressof(*payload) : nullptr;
}
inline bool has_memory(Json const* value) {
    auto modules = value->find("modules");
    return modules != value->end() && modules->is_object() && modules->contains("memory");
}
inline Outcome<Json> index_turn(Json turn) {
    if (!turn.is_object() || !nonempty(&turn, "turn_id") || turn.contains("message_order") ||
        turn.contains("message_records"))
        return {{Code::invalid}};
    auto messages = turn.find("messages");
    if (messages == turn.end() || !messages->is_array())
        return {{Code::invalid}};
    Json message_order = Json::array(), message_records = Json::object();
    for (auto message = messages->begin(); message != messages->end(); ++message) {
        if (!message->is_object() || !nonempty(&*message, "message_id"))
            return {{Code::invalid}};
        auto key = (*message)["message_id"].get<std::string>();
        if (message_records.contains(key))
            return {{Code::invalid}};
        message_order.push_back(key);
        message_records.emplace(transfer::move(key), std::exchange(*message, {}));
    }
    turn.erase("messages");
    turn.emplace("message_order", transfer::move(message_order));
    turn.emplace("message_records", transfer::move(message_records));
    return {{}, transfer::move(turn)};
}
inline bool same_object_keys(Json const* a, Json const* b) noexcept {
    if (!a->is_object() || !b->is_object() || a->size() != b->size())
        return false;
    for (auto x = a->begin(), y = b->begin(); x != a->end(); ++x, ++y)
        if (x.key() != y.key())
            return false;
    return true;
}
inline Outcome<Json> index_snapshot(Json value) {
    if (!identity(&value, false))
        return {{Code::invalid}};
    Json canonical = Json::object();
    for (auto name : {"schema_version", "logical_coroutine_id", "workflow_id", "stage_key",
                      "producer_fencing_token", "runtime_spec_hash", "modules"})
        canonical.emplace(name, std::exchange(value[name], {}));
    auto* payload = memory_payload(&canonical);
    if (!payload)
        return has_memory(&canonical) ? Outcome<Json>{{Code::invalid}}
                                      : Outcome<Json>{{}, transfer::move(canonical)};
    auto turns = payload->find("l1_turns");
    if (turns == payload->end() || !turns->is_array() || payload->contains("turn_order") ||
        payload->contains("turn_records"))
        return {{Code::invalid}};
    Json order = Json::array(), records = Json::object();
    for (auto turn = turns->begin(); turn != turns->end(); ++turn) {
        auto indexed = index_turn(std::exchange(*turn, {}));
        if (!indexed.failure.ok())
            return {indexed.failure};
        auto id = indexed.value["turn_id"].get<std::string>();
        if (records.contains(id))
            return {{Code::invalid}};
        order.push_back(id);
        records.emplace(transfer::move(id), transfer::move(indexed).value);
    }
    payload->erase("l1_turns");
    payload->emplace("turn_order", transfer::move(order));
    payload->emplace("turn_records", transfer::move(records));
    return {{}, transfer::move(canonical)};
}
inline Outcome<Json> restore_order(Json* order, Json* records, std::string_view id_field) {
    if (!order->is_array() || !records->is_object() || order->size() != records->size())
        return {{Code::invalid}};
    Json items = Json::array();
    std::set<std::string> seen;
    for (auto key = order->cbegin(); key != order->cend(); ++key) {
        if (!key->is_string())
            return {{Code::invalid}};
        auto name = key->get<std::string>();
        auto found = records->find(name);
        if (found == records->end() || !seen.insert(name).second || !found->is_object() ||
            !nonempty(&*found, id_field) || (*found)[id_field] != *key)
            return {{Code::invalid}};
        items.push_back(std::exchange(*found, {}));
    }
    return {{}, transfer::move(items)};
}
inline bool valid_order(Json const* order, Json const* records, std::string_view field) {
    if (!order->is_array() || !records->is_object() || order->size() != records->size())
        return false;
    std::set<std::string> seen;
    for (auto key = order->cbegin(); key != order->cend(); ++key) {
        if (!key->is_string())
            return false;
        auto name = key->get<std::string>();
        auto found = records->find(name);
        if (found == records->end() || !seen.insert(name).second || !found->is_object() ||
            !nonempty(&*found, field) || (*found)[field] != *key)
            return false;
    }
    return true;
}
inline bool validate_indexed(Json const* value) {
    if (!identity(value, true))
        return false;
    auto* payload = memory_payload(value);
    if (!payload)
        return !has_memory(value);
    auto order = payload->find("turn_order"), records = payload->find("turn_records");
    if (order == payload->end() || records == payload->end() || payload->contains("l1_turns") ||
        !valid_order(&*order, &*records, "turn_id"))
        return false;
    for (auto turn = records->cbegin(); turn != records->cend(); ++turn) {
        auto mo = turn->find("message_order"), mr = turn->find("message_records");
        if (mo == turn->end() || mr == turn->end() || turn->contains("messages") ||
            !valid_order(&*mo, &*mr, "message_id"))
            return false;
    }
    return true;
}
enum class SnapshotReadView { durable, resident_recovery };
inline Outcome<Json> restore_snapshot(Json value, std::uint64_t sequence, SnapshotReadView view) {
    if (!sequence || !identity(&value, true))
        return {{Code::invalid}};
    value.emplace("sequence", sequence);
    auto* payload = memory_payload(&value);
    if (!payload)
        return has_memory(&value) ? Outcome<Json>{{Code::invalid}}
                                  : Outcome<Json>{{}, transfer::move(value)};
    auto order = payload->find("turn_order"), records = payload->find("turn_records");
    if (order == payload->end() || records == payload->end() || payload->contains("l1_turns"))
        return {{Code::invalid}};
    auto turns = restore_order(&*order, &*records, "turn_id");
    if (!turns.failure.ok())
        return {turns.failure};
    for (auto turn = turns.value.begin(); turn != turns.value.end(); ++turn) {
        auto mo = turn->find("message_order"), mr = turn->find("message_records");
        if (mo == turn->end() || mr == turn->end() || turn->contains("messages"))
            return {{Code::invalid}};
        auto messages = restore_order(&*mo, &*mr, "message_id");
        if (!messages.failure.ok())
            return {messages.failure};
        turn->erase("message_order");
        turn->erase("message_records");
        turn->emplace("messages", transfer::move(messages).value);
        // Resident recovery never reinstates an in-flight continuation. Only
        // the detached recovery view is amended; the durable index stays exact.
        if (view == SnapshotReadView::resident_recovery) {
            auto state = turn->find("state");
            if (state != turn->end() && *state == "active") {
                state->get_ptr<std::string*>()->assign("interrupted");
                auto metadata = turn->find("metadata");
                if (metadata == turn->end() || !metadata->is_object())
                    turn->update({{"metadata", Json::object()}});
                (*turn)["metadata"].update({{"interrupt_reason", "resident process restart"}});
            }
        }
    }
    payload->erase("turn_order");
    payload->erase("turn_records");
    payload->emplace("l1_turns", transfer::move(turns).value);
    return {{}, transfer::move(value)};
}
inline Outcome<Json> restore_snapshot(Json value, std::uint64_t sequence) {
    return restore_snapshot(transfer::move(value), sequence, SnapshotReadView::durable);
}
enum class DeltaKind : unsigned { set = 0, erase = 1, append = 2 };
using Path = std::vector<std::string>;
enum class DeltaScope { complete, history_shell };
inline void changes(Json const* old, Json const* current, Path* path, Json* result,
                    DeltaScope scope) {
    // The revision cursor owns the diff for this one indexed map. A replacement
    // of any ancestor is still visible to the caller and forces a base record.
    const auto turn_index = (path->size() == 4 || path->size() == 6) && (*path)[0] == "modules" &&
                            (*path)[1] == "memory" && (*path)[2] == "payload" &&
                            (*path)[3] == "turn_records";
    if (scope == DeltaScope::history_shell && turn_index && path->size() == 4)
        return;
    // Avoid a whole-tree equality scan before recursively discovering changes.
    if (old->is_object() && current->is_object()) {
        // These two private lookup maps have independent order arrays. A
        // partial capture may retain their insertion order when turns move.
        // Preserve byte-sensitive key order everywhere in the actual payload.
        const bool lookup = turn_index && (path->size() == 4 || (*path)[5] == "message_records");
        bool order_compatible = path->empty() || lookup;
        if (!order_compatible) {
            order_compatible = true;
            auto prior = old->begin();
            bool seen_new = false;
            for (auto it = current->begin(); it != current->end(); ++it) {
                if (!old->contains(it.key())) {
                    seen_new = true;
                    continue;
                }
                if (seen_new) {
                    order_compatible = false;
                    break;
                }
                while (prior != old->end() && !current->contains(prior.key()))
                    ++prior;
                if (prior == old->end() || prior.key() != it.key()) {
                    order_compatible = false;
                    break;
                }
                ++prior;
            }
        }
        if (!order_compatible) {
            result->push_back(
                Json::array({static_cast<unsigned>(DeltaKind::set), *path, *current}));
            return;
        }
        for (auto it = old->begin(); it != old->end(); ++it)
            if (!current->contains(it.key())) {
                path->push_back(it.key());
                result->push_back(Json::array({static_cast<unsigned>(DeltaKind::erase), *path}));
                path->pop_back();
            }
        for (auto it = current->begin(); it != current->end(); ++it) {
            path->push_back(it.key());
            auto prior = old->find(it.key());
            if (prior == old->end())
                result->push_back(
                    Json::array({static_cast<unsigned>(DeltaKind::set), *path, it.value()}));
            else
                changes(&*prior, &it.value(), path, result, scope);
            path->pop_back();
        }
        return;
    }
    if (*old == *current)
        return;
    if (old->is_array() && current->is_array() && old->size() < current->size() &&
        std::equal(old->begin(), old->end(), current->begin())) {
        Json tail = Json::array();
        for (auto i = old->size(); i < current->size(); ++i)
            tail.push_back((*current)[i]);
        result->push_back(
            Json::array({static_cast<unsigned>(DeltaKind::append), *path, transfer::move(tail)}));
        return;
    }
    result->push_back(Json::array({static_cast<unsigned>(DeltaKind::set), *path, *current}));
}
inline Json delta(Json const* old, Json const* value, DeltaScope scope) {
    Json result = Json::array();
    Path path;
    changes(old, value, &path, &result, scope);
    return result;
}
inline Json delta(Json const* old, Json const* value) {
    return delta(old, value, DeltaScope::complete);
}
inline bool apply(Json* value, Json operations) {
    if (!operations.is_array())
        return false;
    for (auto operation = operations.begin(); operation != operations.end(); ++operation) {
        if (!operation->is_array() || operation->size() < 2 || !unsigned_number(&(*operation)[0]) ||
            !(*operation)[1].is_array() || (*operation)[1].empty() || (*operation)[1].size() > 128)
            return false;
        auto kind = (*operation)[0].get<std::uint64_t>();
        if (kind > static_cast<unsigned>(DeltaKind::append) ||
            operation->size() != (kind == 1 ? 2 : 3))
            return false;
        auto* path = &(*operation)[1];
        Json* parent = value;
        for (std::size_t i = 0; i + 1 < path->size(); ++i) {
            if (!parent->is_object() || !(*path)[i].is_string())
                return false;
            auto found = parent->find((*path)[i].get_ref<std::string const&>());
            if (found == parent->end())
                return false;
            parent = std::addressof(*found);
        }
        if (!parent->is_object() || !path->back().is_string())
            return false;
        auto name = path->back().get<std::string>();
        if (kind == 0)
            (*parent)[name].swap((*operation)[2]);
        else if (kind == 1) {
            if (!parent->erase(name))
                return false;
        } else {
            auto found = parent->find(name);
            if (found == parent->end() || !found->is_array() || !(*operation)[2].is_array())
                return false;
            auto* tail = &(*operation)[2];
            for (auto item = tail->begin(); item != tail->end(); ++item)
                found->push_back(std::exchange(*item, {}));
        }
    }
    return plain_json(value);
}
inline std::string spec(Json const* v) {
    auto i = v->find("runtime_spec_hash");
    return i != v->end() && i->is_string() ? i->get<std::string>() : std::string{};
}
}
