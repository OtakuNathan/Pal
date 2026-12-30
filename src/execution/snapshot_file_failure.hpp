#pragma once

namespace pal::native_v1::execution::snapshots::files {
enum class FileCode { ok, invalid, system, crypto, overflow };
enum class FileStage {
    none,
    directory,
    identity,
    open,
    digest,
    write,
    mode,
    sync_file,
    close_file,
    publish,
    remove_pending,
    sync_directory,
    unlink,
    scan,
    close_directory,
    source_open,
    source_range,
    source_read,
    source_close,
    preview_open,
    preview_read,
    preview_size,
    preview_close
};
struct Failure {
    FileCode code = FileCode::ok;
    FileStage stage = FileStage::none;
    int system_error = 0;
    int cleanup_error = 0;
    [[nodiscard]] bool ok() const noexcept {
        return code == FileCode::ok;
    }
};
}
