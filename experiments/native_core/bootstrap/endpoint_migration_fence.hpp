#pragma once
#include <cerrno>
#include <optional>
#include <sys/stat.h>
#include <fcntl.h>

namespace pal::native_v1::bootstrap {
enum class EndpointMigrationFenceCode { pending, inspection_failed };
struct EndpointMigrationFenceFailure {
    EndpointMigrationFenceCode code;
    int system = 0;
};
[[nodiscard]] inline std::optional<EndpointMigrationFenceFailure>
inspect_endpoint_migration_marker(int root) noexcept {
    if (root < 0)
        return EndpointMigrationFenceFailure{EndpointMigrationFenceCode::inspection_failed, EBADF};
    struct stat info{};
    int code;
    do {
        code = ::fstatat(root, "endpoint-id-migration.json", &info, AT_SYMLINK_NOFOLLOW);
    } while (code && errno == EINTR);
    if (!code)
        return EndpointMigrationFenceFailure{EndpointMigrationFenceCode::pending};
    if (errno == ENOENT)
        return {};
    return EndpointMigrationFenceFailure{EndpointMigrationFenceCode::inspection_failed, errno};
}
}
