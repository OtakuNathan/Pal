#pragma once
#include <cstdint>
#include <string>

namespace pal::native_v1::history {
struct OwnerStamp {
    std::string incarnation, cut_id;
    std::uint64_t whole = 0, intra = 0, revision = 0, generation = 0;
    friend bool operator==(OwnerStamp const&, OwnerStamp const&) = default;
};
}
