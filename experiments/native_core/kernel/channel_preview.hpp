#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <new>
#include <span>
#include <type_traits>
#include <utility>
#include <variant>

namespace pal::native_v1::presentation {
// The synchronous facade call owns the lifetime of the input text.
struct Text {
    std::variant<std::span<std::uint8_t const>, std::span<std::uint16_t const>,
                 std::span<std::uint32_t const>>
        units;
};
struct Extent {
    std::size_t value;
};
enum class Reserve { ready, exhausted };
enum class Delivery { recorded, unreserved };

class ChannelPreview {
    template <class Unit> struct Storage {
        using unit_type = Unit;
        std::unique_ptr<Unit[]> data;
        std::size_t capacity;
        Storage() noexcept : data{}, capacity{} {}
        Storage(std::unique_ptr<Unit[]> value, std::size_t count) noexcept
            : data(std::move(value)), capacity(count) {}
    };
    std::variant<Storage<std::uint8_t>, Storage<std::uint16_t>, Storage<std::uint32_t>> storage_{
        std::in_place_index<0>};
    std::size_t size_{};
    const std::size_t byte_limit_;

    template <class Unit> Reserve grow(std::size_t extra) noexcept {
        auto limit = byte_limit_ / sizeof(Unit);
        if (size_ > limit || extra > limit - size_)
            return Reserve::exhausted;
        auto needed = size_ + extra;
        auto current = std::get_if<Storage<Unit>>(&storage_);
        if (current && needed <= current->capacity)
            return Reserve::ready;
        auto capacity = needed;
        if (current)
            capacity = std::max(needed, current->capacity +
                                            std::min(current->capacity, limit - current->capacity));
        std::unique_ptr<Unit[]> data(new (std::nothrow) Unit[capacity]);
        if (!data)
            return Reserve::exhausted;
        if (size_)
            std::visit(
                [&](auto previous) { std::copy(previous.begin(), previous.end(), data.get()); },
                text().units);
        storage_ = Storage<Unit>{std::move(data), capacity};
        return Reserve::ready;
    }

  public:
    explicit ChannelPreview(Extent limit) noexcept
        : byte_limit_(std::min(
              limit.value, static_cast<std::size_t>(std::numeric_limits<std::ptrdiff_t>::max()))) {}
    Reserve reserve(Text input) noexcept {
        return std::visit(
            [this](auto const& current, auto units) -> Reserve {
                using Existing = typename std::decay_t<decltype(current)>::unit_type;
                using Incoming = typename decltype(units)::value_type;
                using Unit =
                    std::conditional_t<(sizeof(Incoming) > sizeof(Existing)), Incoming, Existing>;
                return units.empty() ? Reserve::ready : grow<Unit>(units.size());
            },
            storage_, input.units);
    }
    Delivery append_reserved(Text input) noexcept {
        return std::visit(
            [this](auto& current, auto units) -> Delivery {
                using Existing = typename std::decay_t<decltype(current)>::unit_type;
                using Incoming = typename decltype(units)::value_type;
                if (units.empty())
                    return Delivery::recorded;
                if constexpr (sizeof(Incoming) > sizeof(Existing)) {
                    return Delivery::unreserved;
                } else {
                    if (units.size() > current.capacity - size_)
                        return Delivery::unreserved;
                    std::copy(units.begin(), units.end(), current.data.get() + size_);
                    size_ += units.size();
                    return Delivery::recorded;
                }
            },
            storage_, input.units);
    }
    bool has_text() const noexcept {
        return size_ != 0;
    }
    void clear() noexcept {
        size_ = 0;
    }
    Text text() const noexcept {
        return std::visit(
            [this](auto const& current) -> Text {
                using Unit = typename std::decay_t<decltype(current)>::unit_type;
                return {std::span<Unit const>{current.data.get(), size_}};
            },
            storage_);
    }
    Extent matched(Text accepted) const noexcept {
        return {std::visit(
            [this](auto prefix, auto value) -> std::size_t {
                if (!size_ || size_ > value.size())
                    return 0;
                return std::equal(prefix.begin(), prefix.end(), value.begin()) ? size_ : 0;
            },
            text().units, accepted.units)};
    }
};
}
