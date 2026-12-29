#pragma once
#include "package_prepare.hpp"
#include <map>

namespace pal::native_v1::config::packages::artifact {
// The worker owns the inspected bytes until staging. Never reopen an entry
// by a manifest-supplied path between validation and publication.
[[nodiscard]] bool safe_path(std::string_view);
using Files = std::map<std::string, std::string, std::less<>>;
struct Snapshot {
    Record target;
    std::string version, sha256;
    std::optional<std::string> wheel, hooks;
    Files files;
};
using Result = std::variant<Snapshot, Failure>;
struct ProviderWheel {
    std::string id, version, sha256;
    Files host;
};
[[nodiscard]] std::variant<ProviderWheel, Failure> provider_wheel(std::string path,
                                                                  std::stop_token stop);
[[nodiscard]] Result cached(CachedArtifact);
[[nodiscard]] Result archive_file(std::string path, std::stop_token stop);
[[nodiscard]] inline Result archive_file(std::string path) {
    return archive_file(transfer::move(path), {});
}

// Caller holds the runtime installation lock through cache publication.
[[nodiscard]] Result admit(std::string root, std::string path, std::stop_token stop);
[[nodiscard]] inline Result admit(std::string root, std::string path) {
    return admit(transfer::move(root), transfer::move(path), {});
}

}
