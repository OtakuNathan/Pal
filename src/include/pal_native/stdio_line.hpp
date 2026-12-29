#pragma once
#include "storage/owner.hpp"
#include <string>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <string_view>

namespace pal::native_v1::stdio {
// One stdio record, including the newline. Keep normal diagnostics on the
// stack. If a large record cannot be assembled, still emit every part.
inline void line(std::FILE* stream, std::initializer_list<std::string_view> fields) noexcept {
    char local[512];
    std::size_t total = 1;
    for (auto* field = fields.begin(); field != fields.end(); ++field) {
        auto size = field->size();
        if (size > std::numeric_limits<std::size_t>::max() - total) {
            std::fputs("Diagnostic size overflow\n", stream);
            return;
        }
        total += size;
    }
    auto owned = total > sizeof(local) ? storage::try_array<char>(total) : nullptr;
    if (!owned && total > sizeof(local)) {
        for (auto* field = fields.begin(); field != fields.end(); ++field) {
            auto part = *field;
            std::fwrite(part.data(), 1, part.size(), stream);
        }
        std::fputc('\n', stream);
        return;
    }
    auto* data = owned ? owned.get() : local;
    std::size_t cursor = 0;
    for (auto* field = fields.begin(); field != fields.end(); ++field) {
        auto part = *field;
        std::memcpy(data + cursor, part.data(), part.size());
        cursor += part.size();
    }
    data[cursor] = '\n';
    std::fwrite(data, 1, total, stream);
}
}
