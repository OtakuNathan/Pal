#pragma once
#include "python_receipts.hpp"
namespace portal::image {
using SourceReceipt = ::pal::native_v1::history::role_memory_source::Receipt;
template <> struct Codec<SourceReceipt> {
    static Object to(SourceReceipt value) noexcept {
        return receipt(static_cast<int>(value.code), static_cast<int>(value.stage),
                       value.sqlite_code, value.system_code);
    }
};
}
