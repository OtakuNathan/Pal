#pragma once
#include "../transfer.hpp"
#include "owner.hpp"
#include <algorithm>
#include <span>
#include <type_traits>

namespace pal::native_v1::storage {
// Fallible scratch space for line spans, indices and diff rows. The live
// prefix is contiguous and sortable. Unused capacity (including a popped tail)
// needs no destruction when constructing a new row in that space.
template <class T> class ScratchList {
    static_assert(std::is_trivially_destructible_v<T>);
    static_assert(std::is_nothrow_move_constructible_v<T> && std::is_nothrow_move_assignable_v<T>);
    std::unique_ptr<T[]> data_;
    std::size_t capacity_ = 0;
    bool grow() noexcept {
        if (size > static_cast<std::size_t>(PTRDIFF_MAX) / sizeof(T) / 2)
            return false;
        const auto count = size ? size * 2 : 8;
        auto next = try_array<T>(count);
        if (!next)
            return false;
        if (size)
            std::ranges::move(items(), next.get());
        data_.reset(next.release());
        capacity_ = count;
        return true;
    }

  public:
    std::size_t size = 0;
    std::span<T> items() noexcept {
        return {data_.get(), size};
    }
    std::span<T const> items() const noexcept {
        return {data_.get(), size};
    }
    bool push(T item) noexcept {
        if (size == capacity_ && !grow())
            return false;
        std::construct_at(data_.get() + size, transfer::move(item));
        ++size;
        return true;
    }
};
}
