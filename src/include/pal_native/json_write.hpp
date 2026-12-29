#pragma once
#include <nlohmann/json.hpp>
#include <type_traits>
#include "transfer.hpp"

namespace pal::native_v1::wire_json {
// Construct the value before looking up the slot. Growing an ordered
// object may invalidate iterators to its existing keys and values.
template <class T>
concept Document = std::is_same_v<T, nlohmann::ordered_json> || std::is_same_v<T, nlohmann::json>;
template <Document T, class Key> void put(T* object, Key key, std::type_identity_t<T> value) {
    (*object)[transfer::move(key)].swap(value);
}
template <Document T> void replace(T* slot, std::type_identity_t<T> value) {
    slot->swap(value);
}
}
