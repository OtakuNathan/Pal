#pragma once
#include "pal_native/prompt_ir.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace pal::native_v1::history {
struct TurnKey {
    std::string id;
    std::uint64_t token;
    friend bool operator==(TurnKey, TurnKey) = default;
};
struct CheckpointCursor {
    std::uint64_t table = 0;
    std::vector<TurnKey> keys;
};

// Count and emit the same ordered MessagePack representation. Every write
// checks the transfer bound before arithmetic or allocation. The counter
// never walks through the contents of a string or binary payload.
template <bool Capture> class CheckpointPacker final {
    std::vector<std::uint8_t> packed_;
    std::size_t const limit_;
    std::size_t size_{};
    bool exceeded_{};

    bool bytes(auto value) {
        auto count = value.size();
        if (exceeded_ || count > limit_ - size_) {
            exceeded_ = true;
            return false;
        }
        if (!count)
            return true;
        if constexpr (Capture) {
            const auto required = size_ + count;
            const auto capacity = packed_.capacity();
            if (required > capacity) {
                const auto growth = capacity > limit_ / 2 ? limit_ : capacity * 2;
                packed_.reserve(
                    std::max(required, std::max(growth, std::min(limit_, std::size_t{4096}))));
            }
            packed_.insert(packed_.end(), value.begin(), value.end());
        }
        size_ += count;
        return true;
    }
    bool number(std::uint8_t tag, std::uint64_t value, unsigned extent) {
        std::array<char, 9> data{};
        data[0] = static_cast<char>(tag);
        for (unsigned i = 0; i < extent; ++i)
            data[i + 1] = static_cast<char>(value >> (8 * (extent - 1 - i)));
        return bytes(std::string_view(data.data(), extent + 1));
    }
    bool integer(std::uint64_t value) {
        if (value <= 0x7f)
            return number(static_cast<std::uint8_t>(value), 0, 0);
        if (value <= 0xff)
            return number(0xcc, value, 1);
        if (value <= 0xffff)
            return number(0xcd, value, 2);
        if (value <= 0xffffffff)
            return number(0xce, value, 4);
        return number(0xcf, value, 8);
    }
    bool array(std::size_t count) {
        if (count <= 15)
            return number(static_cast<std::uint8_t>(0x90 | count), 0, 0);
        if (count <= 65535)
            return number(0xdc, count, 2);
        if (count <= std::numeric_limits<std::uint32_t>::max())
            return number(0xdd, count, 4);
        exceeded_ = true;
        return false;
    }
    bool string(std::string_view value) {
        auto size = value.size();
        if (size <= 31) {
            if (!number(static_cast<std::uint8_t>(0xa0 | size), 0, 0))
                return false;
        } else if (size <= 255) {
            if (!number(0xd9, size, 1))
                return false;
        } else if (size <= 65535) {
            if (!number(0xda, size, 2))
                return false;
        } else if (size <= std::numeric_limits<std::uint32_t>::max()) {
            if (!number(0xdb, size, 4))
                return false;
        } else {
            exceeded_ = true;
            return false;
        }
        return bytes(value);
    }
    bool keys(std::vector<TurnKey> const* value) {
        if (!array(value->size()))
            return false;
        for (auto key = (*value).cbegin(); key != (*value).cend(); ++key)
            if (!array(2) || !string(key->id) || !integer(key->token))
                return false;
        return true;
    }

    bool signed_integer(std::int64_t value) {
        if (value >= 0)
            return integer(static_cast<std::uint64_t>(value));
        if (value >= -32)
            return number(static_cast<std::uint8_t>(value), 0, 0);
        auto bits = static_cast<std::uint64_t>(value);
        if (value >= INT8_MIN)
            return number(0xd0, bits, 1);
        if (value >= INT16_MIN)
            return number(0xd1, bits, 2);
        if (value >= INT32_MIN)
            return number(0xd2, bits, 4);
        return number(0xd3, bits, 8);
    }
    bool floating(double value) {
        // The canonical writer narrows only exact, finite float32 values.
        if (value >= std::numeric_limits<float>::lowest() &&
            value <= std::numeric_limits<float>::max() &&
            static_cast<double>(static_cast<float>(value)) == value)
            return number(0xca, std::bit_cast<std::uint32_t>(static_cast<float>(value)), 4);
        return number(0xcb, std::bit_cast<std::uint64_t>(value), 8);
    }
    bool binary(ir::Json::binary_t const* payload) {
        auto count = payload->size();
        const bool ext = payload->has_subtype();
        if (ext && count <= 16 && std::has_single_bit(count)) {
            if (!number(static_cast<std::uint8_t>(0xd4 + std::countr_zero(count)), 0, 0))
                return false;
        } else if (count <= UINT8_MAX) {
            if (!number(ext ? 0xc7 : 0xc4, count, 1))
                return false;
        } else if (count <= UINT16_MAX) {
            if (!number(ext ? 0xc8 : 0xc5, count, 2))
                return false;
        } else if (count <= UINT32_MAX) {
            if (!number(ext ? 0xc9 : 0xc6, count, 4))
                return false;
        } else {
            exceeded_ = true;
            return false;
        }
        if (ext && !number(static_cast<std::uint8_t>(payload->subtype()), 0, 0))
            return false;
        return bytes(std::span<const std::uint8_t>(payload->data(), count));
    }
    bool map(std::size_t count) {
        if (count <= 15)
            return number(static_cast<std::uint8_t>(0x80 | count), 0, 0);
        if (count <= UINT16_MAX)
            return number(0xde, count, 2);
        if (count <= UINT32_MAX)
            return number(0xdf, count, 4);
        exceeded_ = true;
        return false;
    }

  public:
    explicit CheckpointPacker(std::size_t limit, std::size_t initial) : limit_(limit) {
        if constexpr (Capture)
            packed_.reserve(std::min(limit, initial));
    }
    explicit CheckpointPacker(std::size_t limit) : CheckpointPacker(limit, 0) {}
    bool append(ir::Json const* value) {
        using Kind = ir::Json::value_t;
        switch (value->type()) {
        case Kind::null:
            return number(0xc0, 0, 0);
        case Kind::boolean:
            return number(value->get<bool>() ? 0xc3 : 0xc2, 0, 0);
        case Kind::number_unsigned:
            return integer(value->get<std::uint64_t>());
        case Kind::number_integer:
            return signed_integer(value->get<std::int64_t>());
        case Kind::number_float:
            return floating(value->get<double>());
        case Kind::string:
            return string(*value->get_ptr<std::string const*>());
        case Kind::binary:
            return binary(value->get_ptr<ir::Json::binary_t const*>());
        case Kind::array:
            if (!array(value->size()))
                return false;
            for (auto item = value->cbegin(); item != value->cend(); ++item)
                if (!append(&*item))
                    return false;
            return true;
        case Kind::object:
            if (!map(value->size()))
                return false;
            for (auto entry = value->cbegin(); entry != value->cend(); ++entry)
                if (!string(entry.key()) || !append(&*entry))
                    return false;
            return true;
        case Kind::discarded:
            return false;
        }
        return false;
    }
    bool begin(CheckpointCursor const* current, CheckpointCursor const* prior, std::size_t count) {
        if (size_ != 0 || exceeded_)
            return false;
        // Preserve the insertion order of checkpoint_payload, including
        // the empty prior keys for a replacement table.
        bool same = current->table == prior->table;
        return number(0x85, 0, 0) && string("table") && integer(current->table) &&
               string("prior_table") && integer(same ? current->table : 0) && string("prior") &&
               (same ? keys(&prior->keys) : array(0)) && string("keys") && keys(&current->keys) &&
               string("changed") && array(count);
    }
    // Encode the existing ordered turn object up to its final messages array.
    // The payload that follows consists of complete MessagePack objects.
    bool begin_messages(ir::Json const* header, std::size_t count) {
        if (!header->is_object() || header->empty() || !header->contains("messages") ||
            !map(header->size()))
            return false;
        for (auto field = header->cbegin(); field != header->cend(); ++field) {
            if (!string(field.key()))
                return false;
            if (field.key() == "messages")
                return std::next(field) == header->cend() && field->is_array() && field->empty() &&
                       array(count);
            if (!append(&*field))
                return false;
        }
        return false;
    }
    bool exceeded() const noexcept {
        return exceeded_;
    }
    std::size_t size() const noexcept {
        return size_;
    }
    std::vector<std::uint8_t> finish()
        requires(Capture)
    {
        return std::exchange(packed_, {});
    }
};
using CheckpointBufferSink = CheckpointPacker<true>;
inline std::optional<std::size_t> checkpoint_packed_size(ir::Json const* value, std::size_t limit) {
    CheckpointPacker<false> counter(limit);
    if (!counter.append(value))
        return {};
    return counter.size();
}
}
