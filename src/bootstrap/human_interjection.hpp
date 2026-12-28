#pragma once
#include <lease/lease.hpp>
#include <pal_native/prompt_ir.hpp>
#include <string>
#include <vector>

namespace pal::native_v1::bootstrap {
// Synchronous, owner-lane transaction at a sealed tool round. A refusal
// leaves every physical input in place. No reply handle enters history.
struct HumanInterjection {
    virtual bool publish(std::vector<std::string> messages) noexcept = 0;
    virtual bool observe(std::string, std::optional<ir::SnapshotRef>) noexcept {
        return false;
    }
    virtual void admitted(std::string) noexcept {}
    virtual ~HumanInterjection() = default;
};
using InterjectionAccess = lease::access::exclusive_access<HumanInterjection>;
inline constexpr char interjection_ack[] =
    "Message added to the active conversation. Its response will be delivered there.";
}
