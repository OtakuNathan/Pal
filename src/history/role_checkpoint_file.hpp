#pragma once
#include "../include/pal_native/interop/posix/open/flags.hpp"
#include "../include/pal_native/interop/posix/open/file.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "role_checkpoint_auth.hpp"
#include "../persistence/io.hpp"

namespace pal::native_v1::history::role_checkpoint_file {
namespace p = persistence;
namespace auth = role_checkpoint_auth;
// The existing Manager owns session/fencing and transaction ordering. This
// file port owns only the exact encrypted current.json record beneath the
// declared runtime root, never a caller-selected destination or plaintext.
enum class Code {
    ok,
    absent,
    invalid_path,
    invalid_record,
    identity_mismatch,
    io,
    changed,
    invalid_version
};
enum class Stage {
    input,
    root,
    directory,
    open,
    stat,
    read,
    close,
    temporary,
    write,
    file_sync,
    replace,
    directory_sync,
    inventory,
    retire
};
struct Receipt {
    Code code = Code::ok;
    Stage stage = Stage::input;
    int system{};
    p::Extent extent = p::Extent::not_applied;
    int cleanup{};
    std::string raw{};
    void fail(Stage at, int error) noexcept {
        code = Code::io;
        stage = at;
        system = error;
    }
};
inline constexpr auto max_envelope = p::max_record * 4 / 3 + 4096;
inline constexpr char current_name[] = "current.json";
inline bool component(std::string_view id) noexcept {
    return !id.empty() && id != "." && id != ".." && std::ranges::all_of(id, [](unsigned char c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
               c == '_' || c == '.' || c == '-';
    });
}
inline Receipt io(Stage stage, int system, p::Extent extent) noexcept {
    return {Code::io, stage, system, extent};
}
inline Receipt io(Stage stage, int system) noexcept {
    return io(stage, system, p::Extent::not_applied);
}
inline Receipt io(Stage stage) noexcept {
    return io(stage, errno);
}
using Directory = std::variant<Receipt, p::Descriptor>;
inline Directory checkpoint_directory(std::string root, bool create) {
    if (root.empty() || root.find('\0') != root.npos)
        return Receipt{Code::invalid_path};
    p::Descriptor parent(::pal::native_v1::posix::open_file(
        root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (!parent.valid())
        return errno == ENOENT && !create ? Receipt{Code::absent, Stage::root} : io(Stage::root);
    for (auto name : {"data", "bunshin", "checkpoints"}) {
        auto child = p::open_child(parent.get(), name, create);
        if (!child.failure.ok())
            return io(Stage::directory, child.failure.system);
        if (!child.value.valid())
            return Receipt{Code::absent, Stage::directory};
        parent.reset(transfer::move(child).value);
    }
    return parent;
}
inline Directory session_directory(std::string root, std::string session, bool create) {
    if (!component(session))
        return Receipt{Code::invalid_path};
    auto opened = checkpoint_directory(transfer::move(root), create);
    if (std::holds_alternative<Receipt>(opened))
        return std::get<Receipt>(transfer::move(opened));
    auto parent = std::get<p::Descriptor>(transfer::move(opened));
    auto child = p::open_child(parent.get(), session.c_str(), create);
    if (!child.failure.ok())
        return io(Stage::directory, child.failure.system);
    if (!child.value.valid())
        return Receipt{Code::absent, Stage::directory};
    parent.reset(transfer::move(child).value);
    return parent;
}
inline Receipt admitted_record(std::string_view raw, std::string_view session) {
    auto admitted = auth::decode_envelope(raw);
    auto* envelope = std::get_if<auth::PublicEnvelope>(&admitted);
    if (!envelope)
        return {Code::invalid_record};
    if (envelope->identity[0] != session)
        return {Code::identity_mismatch};
    return {};
}
enum class RecordKind { current, continuation };
inline Receipt read_record(p::Descriptor directory, RecordKind kind) {
    const auto* name = kind == RecordKind::current ? current_name : "continuation-input.json";
    p::Descriptor input(::pal::native_v1::posix::open_at(
        directory.get(), name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    if (!input.valid())
        return errno == ENOENT ? Receipt{Code::absent, Stage::open} : io(Stage::open);
    auto before = p::fingerprint(input.get(), 0);
    if (!before.failure.ok())
        return before.failure.code == p::Code::invalid ? Receipt{Code::invalid_path, Stage::stat}
                                                       : io(Stage::stat, before.failure.system);
    if (!before.value.size || before.value.size > max_envelope)
        return {Code::invalid_record, Stage::stat};
    std::string raw(static_cast<std::size_t>(before.value.size), '\0');
    if (!p::read_bytes(input.get(), std::as_writable_bytes(std::span(raw))))
        return io(Stage::read);
    auto after = p::fingerprint(input.get(), 0);
    if (!after.failure.ok() || before.value != after.value)
        return {Code::changed, Stage::stat, after.failure.system};
    // Verify that the fixed name still denotes the same observed file.
    p::Descriptor selected(::pal::native_v1::posix::open_at(
        directory.get(), name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    if (!selected.valid())
        return {Code::changed, Stage::open, errno};
    auto named = p::fingerprint(selected.get(), 1);
    if (!named.failure.ok() || before.value != named.value)
        return {Code::changed, Stage::stat, named.failure.system};
    if (auto error = selected.close())
        return io(Stage::close, error);
    if (auto error = input.close())
        return io(Stage::close, error);
    if (auto error = directory.close())
        return io(Stage::close, error);
    return {Code::ok, Stage::read, 0, p::Extent::not_applied, 0, transfer::move(raw)};
}
inline Receipt read(std::string root, std::string session) {
    auto opened = session_directory(transfer::move(root), session, false);
    if (std::holds_alternative<Receipt>(opened))
        return std::get<Receipt>(transfer::move(opened));
    auto read = read_record(std::get<p::Descriptor>(transfer::move(opened)), RecordKind::current);
    if (read.code != Code::ok)
        return read;
    auto admitted = admitted_record(read.raw, session);
    return admitted.code == Code::ok ? transfer::move(read) : transfer::move(admitted);
}
inline Receipt read_selected_attempt(std::string root, std::string session, std::string attempt) {
    if (root.empty() || root.find('\0') != root.npos || !component(session) || !component(attempt))
        return {Code::invalid_path};
    p::Descriptor opened(::pal::native_v1::posix::open_file(
        root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (!opened.valid())
        return errno == ENOENT ? Receipt{Code::absent, Stage::root} : io(Stage::root);
    for (auto name : {"data", "bunshin", "runtime", "invocations", session.c_str(),
                      "session-attempts", attempt.c_str()}) {
        auto child = p::open_child(opened.get(), name, false);
        if (!child.failure.ok())
            return io(Stage::directory, child.failure.system);
        if (!child.value.valid())
            return {Code::absent, Stage::directory};
        opened.reset(transfer::move(child).value);
    }
    return read_record(transfer::move(opened), RecordKind::continuation);
}
inline Receipt publish(std::string root, std::string session, std::string raw) {
    if (!component(session))
        return {Code::invalid_path};
    auto admitted = admitted_record(raw, session);
    if (admitted.code != Code::ok)
        return admitted;
    auto opened = session_directory(transfer::move(root), session, true);
    if (std::holds_alternative<Receipt>(opened))
        return std::get<Receipt>(transfer::move(opened));
    auto directory = std::get<p::Descriptor>(transfer::move(opened));
    // Do not replace a non-file or a symlink. Existing directory custody is
    // held by the Manager transaction, not by this isolated storage effect.
    struct stat previous{};
    if (::fstatat(directory.get(), current_name, &previous, AT_SYMLINK_NOFOLLOW) == 0) {
        if (!S_ISREG(previous.st_mode))
            return {Code::invalid_path, Stage::stat};
    } else if (errno != ENOENT)
        return io(Stage::stat);
    if (::fchmod(directory.get(), 0700) != 0)
        return io(Stage::directory);
    auto nonce = p::random_hash();
    if (!nonce.failure.ok())
        return io(Stage::temporary, EIO);
    auto temporary = ".current.json." + p::hex(nonce.value) + ".tmp";
    p::Descriptor output(::pal::native_v1::posix::open_at(
        directory.get(), temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW,
        0600));
    if (!output.valid())
        return io(Stage::temporary);
    Receipt result;
    if (::fchmod(output.get(), 0600) != 0 || !p::write_text(output.get(), raw, 0))
        result.fail(Stage::write, errno);
    if (result.code == Code::ok && ::fsync(output.get()) != 0)
        result.fail(Stage::file_sync, errno);
    if (auto error = output.close(); error) {
        if (result.code == Code::ok)
            result.fail(Stage::close, error);
        else
            result.cleanup = error;
    }
    if (result.code == Code::ok &&
        ::renameat(directory.get(), temporary.c_str(), directory.get(), current_name) != 0)
        result.fail(Stage::replace, errno);
    if (result.code != Code::ok) {
        if (::unlinkat(directory.get(), temporary.c_str(), 0) != 0 && errno != ENOENT &&
            !result.cleanup)
            result.cleanup = errno;
        return result;
    }
    if (::fsync(directory.get()) != 0)
        return io(Stage::directory_sync, errno, p::Extent::unknown);
    if (auto error = directory.close())
        return io(Stage::close, error, p::Extent::committed);
    return {Code::ok, Stage::directory_sync, 0, p::Extent::committed};
}
struct InventoryReceipt {
    Receipt status;
    std::vector<std::string> sessions;
};
struct Stream {
    DIR* value;
    explicit Stream(DIR* input) noexcept : value(input) {}
    Stream(Stream const&) = delete;
    Stream& operator=(Stream const&) = delete;
    ~Stream() {
        if (value)
            (void)::closedir(value);
    }
    int close() noexcept {
        if (!value)
            return 0;
        return ::closedir(std::exchange(value, nullptr)) == 0 ? 0 : errno;
    }
};
inline bool same_inode(struct stat a, struct stat b) noexcept {
    return a.st_dev == b.st_dev && a.st_ino == b.st_ino;
}
inline InventoryReceipt inventory(std::string root) {
    auto opened = checkpoint_directory(transfer::move(root), false);
    if (std::holds_alternative<Receipt>(opened))
        return {std::get<Receipt>(transfer::move(opened)), {}};
    auto directory = std::get<p::Descriptor>(transfer::move(opened));
    int duplicate = posix::duplicate_cloexec(directory.get(), 0);
    if (duplicate < 0)
        return {io(Stage::inventory), {}};
    Stream stream{::fdopendir(duplicate)};
    if (!stream.value) {
        auto result = io(Stage::inventory);
        if (::close(duplicate))
            result.cleanup = errno;
        return {transfer::move(result), {}};
    }
    std::vector<std::string> sessions;
    while (true) {
        errno = 0;
        auto* entry = ::readdir(stream.value);
        if (!entry) {
            if (errno)
                return {io(Stage::inventory), {}};
            break;
        }
        std::string session(entry->d_name);
        if (!component(session))
            continue;
        struct stat named{};
        if (::fstatat(directory.get(), session.c_str(), &named, AT_SYMLINK_NOFOLLOW) != 0)
            return {io(Stage::inventory), {}};
        if (S_ISLNK(named.st_mode))
            return {{Code::invalid_path, Stage::inventory}, {}};
        if (!S_ISDIR(named.st_mode))
            continue; // unrelated ordinary file
        p::Descriptor child(::pal::native_v1::posix::open_at(
            directory.get(), session.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
        if (!child.valid())
            return {io(Stage::inventory), {}};
        struct stat held{};
        if (::fstat(child.get(), &held) != 0)
            return {io(Stage::stat), {}};
        if (!same_inode(named, held))
            return {{Code::changed, Stage::inventory}, {}};
        struct stat current{};
        if (::fstatat(child.get(), current_name, &current, AT_SYMLINK_NOFOLLOW) == 0) {
            if (!S_ISREG(current.st_mode))
                return {{Code::invalid_path, Stage::inventory}, {}};
            sessions.push_back(transfer::move(session));
        } else if (errno != ENOENT)
            return {io(Stage::inventory), {}};
        if (auto error = child.close())
            return {io(Stage::close, error), {}};
    }
    if (auto error = stream.close())
        return {io(Stage::close, error), {}};
    if (auto error = directory.close())
        return {io(Stage::close, error), {}};
    std::ranges::sort(sessions);
    return {{Code::ok, Stage::inventory}, transfer::move(sessions)};
}
// Terminal authority is established by the existing Manager transaction.
// This effect removes only the fixed file and, optionally, its empty
// directory. It never interprets lifecycle or recursively deletes data.
inline Receipt retire(std::string root, std::string session) {
    if (!component(session))
        return {Code::invalid_path};
    auto opened = checkpoint_directory(transfer::move(root), false);
    if (std::holds_alternative<Receipt>(opened))
        return std::get<Receipt>(transfer::move(opened));
    auto parent = std::get<p::Descriptor>(transfer::move(opened));
    p::Descriptor child(::pal::native_v1::posix::open_at(
        parent.get(), session.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (!child.valid())
        return errno == ENOENT ? Receipt{Code::absent, Stage::directory} : io(Stage::directory);
    struct stat held{}, named{};
    if (::fstat(child.get(), &held) != 0 ||
        ::fstatat(parent.get(), session.c_str(), &named, AT_SYMLINK_NOFOLLOW) != 0)
        return io(Stage::stat);
    if (!same_inode(held, named))
        return {Code::changed, Stage::stat};
    auto extent = p::Extent::not_applied;
    struct stat current{};
    if (::fstatat(child.get(), current_name, &current, AT_SYMLINK_NOFOLLOW) == 0) {
        if (!S_ISREG(current.st_mode))
            return {Code::invalid_path, Stage::stat};
        if (::unlinkat(child.get(), current_name, 0) != 0)
            return io(Stage::retire);
        if (::fsync(child.get()) != 0)
            return io(Stage::directory_sync, errno, p::Extent::unknown);
        extent = p::Extent::committed;
    } else if (errno != ENOENT)
        return io(Stage::stat);
    // Recheck custody before optional empty-directory cleanup. A recreated
    // current file is not a successful retirement, even if an old unlink
    // was committed. Never remove a replacement session directory.
    if (::fstatat(child.get(), current_name, &current, AT_SYMLINK_NOFOLLOW) == 0)
        return {Code::changed, Stage::retire, 0, extent};
    if (errno != ENOENT)
        return io(Stage::stat, errno, extent);
    if (::fstatat(parent.get(), session.c_str(), &named, AT_SYMLINK_NOFOLLOW) != 0)
        return io(Stage::stat, errno, extent);
    if (!same_inode(held, named))
        return {Code::changed, Stage::stat, 0, extent};
    if (::unlinkat(parent.get(), session.c_str(), AT_REMOVEDIR) == 0) {
        if (::fsync(parent.get()) != 0)
            return io(Stage::directory_sync, errno, p::Extent::unknown);
        extent = p::Extent::committed;
    } else {
        if (errno != ENOTEMPTY && errno != EEXIST)
            return io(Stage::retire, errno, extent);
        if (::fstatat(child.get(), current_name, &current, AT_SYMLINK_NOFOLLOW) == 0)
            return {Code::changed, Stage::retire, 0, extent};
        if (errno != ENOENT)
            return io(Stage::stat, errno, extent);
    }
    // If the directory was nonempty, unrelated files were left untouched.
    if (auto error = child.close())
        return io(Stage::close, error, extent);
    if (auto error = parent.close())
        return io(Stage::close, error, extent);
    return {extent == p::Extent::committed ? Code::ok : Code::absent, Stage::retire, 0, extent};
}
}
