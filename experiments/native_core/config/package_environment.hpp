#pragma once
#include "package_hook.hpp"
#include "package_artifact.hpp"

namespace pal::native_v1::config::packages {
// Child-only settings. Never edit the resident interpreter or process environment.
struct BackendIdentity {
    std::string root;
    Record target;
    std::string sha256, filename;
};
struct BackendWheel {
    BackendIdentity identity;
    std::string bytes;
};
struct Environment {
    std::string root;
    [[nodiscard]] std::string python() const {
        return root + "/bin/python";
    }
};
using EnvironmentResult = std::variant<Environment, Failure>;
[[nodiscard]] EnvironmentResult reserve_environment(Distribution, BackendIdentity, std::stop_token);
[[nodiscard]] std::optional<Failure> install_wheel(Distribution, BackendWheel, Environment,
                                                   std::stop_token);
struct FileHook {
    std::string filename, bytes, stage;
    ir::Json context;
    std::optional<Environment> environment;
};
[[nodiscard]] Outcome file_hook(Distribution, FileHook, std::stop_token);
}
