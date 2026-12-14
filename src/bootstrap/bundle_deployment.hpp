#pragma once
#include "pal_native/model_host_values.hpp"

namespace pal::native_v1::bootstrap {
enum class BundleCode {
    executable_location,
    host_location,
    foreign_host,
    directory,
    image_open,
    image_type,
    image_size,
    image_hash,
    image_changed,
    close
};
struct BundleFailure {
    BundleCode code;
    int system = 0;
    std::string identity{};
    int image_cleanup = 0, directory_cleanup = 0;
};
struct BundleInventory {
    model::HostEndpointPolicyQuery query;
};
using BundleRead = std::variant<BundleInventory, BundleFailure>;
using BundleDirectory = std::variant<std::string, BundleFailure>;
[[nodiscard]] BundleDirectory native_bundle_directory();
// Resolves just the generated built-in image roster from the actual loaded
// native host's executable-relative bundle. Persisted model declarations
// cannot contribute filenames, directories or new image identities.
[[nodiscard]] BundleRead read_native_bundle();
[[nodiscard]] bool same_bundle_images(model::HostEndpointPolicyQuery before,
                                      model::HostEndpointPolicyQuery after) noexcept;
}
