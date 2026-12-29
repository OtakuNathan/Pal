#pragma once
#include "package_inventory.hpp"
namespace pal::native_v1::config::packages::storage {
// Internal, descriptor-relative I/O under the caller's package fence.
// Raw records must never be sent through the observation surface.
[[nodiscard]] Outcome read(int directory, std::string name);
struct PublicationError {
    Failure failure;
    bool visible;
};
[[nodiscard]] std::optional<PublicationError> publish(int directory, std::string name,
                                                      std::string_view content, bool exclusive);
}
