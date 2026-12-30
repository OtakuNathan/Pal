#pragma once
#include "../include/pal_native/transfer.hpp"
#include "../include/pal_native/storage/owner.hpp"
#include <memory>
#include <limits>
#include <cstring>
#include <new>
#include <string_view>
namespace pal::native_v1::execution::file_buffer {
struct Buffer {
    std::unique_ptr<char[]> bytes;
    std::size_t size = 0, capacity = 0;
    void clear() noexcept {
        bytes.reset();
        capacity = 0;
        size = 0;
    }
    void take(Buffer* from) noexcept {
        bytes.reset(from->bytes.release());
        size = std::exchange(from->size, 0);
        capacity = std::exchange(from->capacity, 0);
    }
    bool append(char const* source, std::size_t count) noexcept {
        constexpr auto maximum =
            static_cast<std::size_t>(std::numeric_limits<std::ptrdiff_t>::max());
        if (count > maximum - size)
            return false;
        auto needed = size + count;
        if (needed > capacity) {
            auto next = capacity ? capacity : std::size_t{65536};
            while (next < needed)
                next = next > maximum / 2 ? needed : next * 2;
            auto replacement = storage::try_array<char>(next);
            if (!replacement)
                return false;
            if (size)
                std::memcpy(replacement.get(), bytes.get(), size);
            bytes.reset(replacement.release());
            capacity = next;
        }
        if (count)
            std::memcpy(bytes.get() + size, source, count);
        size = needed;
        return true;
    }
};
inline std::string_view view(Buffer const* value) noexcept {
    return {value->size ? value->bytes.get() : "", value->size};
}
}
