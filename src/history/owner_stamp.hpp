#pragma once
#include <utility>
#include <cstdint>
#include <string>

namespace pal::native_v1::history {
struct OwnerStamp {
    std::string incarnation, cut_id;
    std::uint64_t whole = 0, intra = 0, revision = 0, generation = 0;
    bool matches(OwnerStamp const* other) const noexcept {
        return whole == other->whole && intra == other->intra && revision == other->revision &&
               generation == other->generation && incarnation == other->incarnation &&
               cut_id == other->cut_id;
    }
    void replace(OwnerStamp next) noexcept {
        incarnation.assign(std::exchange(next.incarnation, {}));
        cut_id.assign(std::exchange(next.cut_id, {}));
        whole = next.whole;
        intra = next.intra;
        revision = next.revision;
        generation = next.generation;
    }
    friend bool operator==(OwnerStamp, OwnerStamp) = default;
};
}
