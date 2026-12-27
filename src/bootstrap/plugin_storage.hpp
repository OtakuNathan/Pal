#pragma once

#include <filesystem>
#include <optional>

// Offline host tools follow the committed cutover, never stale legacy rows
// or a socket's liveness. A broken private tree cannot select its predecessor.
namespace pal::native_v1::bootstrap {
inline std::optional<std::filesystem::path> plugin_storage_root(std::filesystem::path root,
                                                                std::string name) noexcept {
    namespace fs = std::filesystem;
    std::error_code error;
    auto missing = [](fs::file_status s, std::error_code error) {
        return s.type() == fs::file_type::not_found &&
               (!error || error == std::errc::no_such_file_or_directory);
    };
    auto shared = root / "sidecars";
    auto status = fs::symlink_status(shared, error);
    if (missing(status, error))
        return root;
    if (error || !fs::is_directory(status))
        return {};
    auto marker = fs::symlink_status(shared / "baseline.json", error);
    bool split = !missing(marker, error);
    if (split && (error || !fs::is_regular_file(marker)))
        return {};
    auto state = shared / name;
    auto current = fs::symlink_status(state, error);
    if (missing(current, error) && !split)
        return root;
    if (error || !fs::is_directory(current))
        return {};
    return state;
}
}
