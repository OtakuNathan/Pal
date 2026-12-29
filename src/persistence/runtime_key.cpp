#include "../include/pal_native/interop/posix/open/file.hpp"
#include "../include/pal_native/transfer.hpp"
#include "runtime_key.hpp"
#include "io.hpp"
#include "../security/fernet.hpp"

#if defined(PAL_NATIVE_REQUIRE_MANIFEST_NOEXCEPT) && (defined(__EXCEPTIONS) || defined(_CPPUNWIND))
#error Runtime master key must compile without exceptions
#endif

namespace pal::native_v1::persistence::runtime_key {
namespace {
namespace fern = ::pal::native_v1::security::fernet;
constexpr char key_name[] = "runtime_state.key";
constexpr std::size_t key_file_limit = 4096;
Failure missing_key() noexcept {
    return {Code::authentication, ENOENT};
}
Outcome<Descriptor> create_runtime_root(std::string_view root) noexcept {
    Descriptor parent(posix::open_file(root.front() == '/' ? "/" : ".",
                                       O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (!parent.valid())
        return {io_failure()};
    while (!root.empty()) {
        auto slash = root.find('/');
        auto component = root.substr(0, slash);
        if (!component.empty() && component != ".") {
            auto name = std::string(component);
            auto child = open_child(parent.get(), name.c_str(), component != "..");
            if (!child.failure.ok())
                return {child.failure};
            if (!child.value.valid())
                return {io_failure(ENOENT)};
            if (auto err = parent.close())
                return {io_failure(err)};
            parent.reset(transfer::move(child).value);
        }
        if (slash == std::string_view::npos)
            break;
        root.remove_prefix(slash + 1);
    }
    // open_child has synchronized each newly linked directory in its parent.
    return {{}, transfer::move(parent)};
}
Outcome<Descriptor> security_directory(std::string root, bool create) noexcept {
    if (root.empty() || root.find('\0') != root.npos)
        return {{Code::invalid}};
    Descriptor parent(
        posix::open_file(root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (!parent.valid() && errno == ENOENT && create) {
        auto created = create_runtime_root(root);
        if (!created.failure.ok())
            return created;
        parent.reset(transfer::move(created).value);
    }
    if (!parent.valid())
        return errno == ENOENT && !create ? Outcome<Descriptor>{}
                                          : Outcome<Descriptor>{io_failure()};
    auto data = open_child(parent.get(), "data", create);
    if (!data.failure.ok() || !data.value.valid())
        return data;
    return open_child(data.value.get(), "security", create);
}
Result read_key(int directory) noexcept {
    if (directory < 0)
        return {};
    Descriptor file(
        posix::open_at(directory, key_name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    if (!file.valid())
        return errno == ENOENT ? Result{} : Result{io_failure(), {}};
    auto info = fingerprint(file.get(), 0);
    if (!info.failure.ok())
        return {info.failure, {}};
    if (!info.value.size || info.value.size > key_file_limit)
        return {{Code::authentication}, {}};
    fern::Cleansed raw(Bytes(info.value.size));
    if (!read_all(file.get(), raw.value))
        return {io_failure(), {}};
    auto verified = fingerprint(file.get(), 0);
    if (!verified.failure.ok())
        return {verified.failure, {}};
    if (verified.value != info.value)
        return {{Code::stale}, {}};
    fern::Cleansed encoded(std::array<unsigned char, 44>{});
    std::size_t size = 0;
    for (auto ch : raw.value) {
        if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' || ch == '\f' || ch == '\v')
            continue;
        if (size == encoded.value.size())
            return {{Code::authentication}, {}};
        if (ch == '-')
            ch = '+';
        if (ch == '_')
            ch = '/';
        encoded.value[size++] = ch;
    }
    if (size != encoded.value.size() || encoded.value.back() != '=')
        return {{Code::authentication}, {}};
    for (std::size_t i = 0; i < size - 1; ++i) {
        auto ch = encoded.value[i];
        if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') ||
              ch == '+' || ch == '/'))
            return {{Code::authentication}, {}};
    }
    fern::Cleansed decoded(std::array<unsigned char, 33>{});
    if (EVP_DecodeBlock(decoded.value.data(), encoded.value.data(), static_cast<int>(size)) != 33)
        return {{Code::authentication}, {}};
    fern::Cleansed hash(Hash{});
    std::copy_n(decoded.value.begin(), hash.value.size(), hash.value.begin());
    return {{}, Key(hash.value)};
}
Outcome<bool> archive_evidence(int core) noexcept {
    auto outbox = open_child(core, "history-outbox", false);
    if (!outbox.failure.ok() || !outbox.value.valid())
        return {outbox.failure, false};
    if (::flock(outbox.value.get(), LOCK_SH | LOCK_NB) != 0)
        return {errno == EWOULDBLOCK || errno == EAGAIN ? Failure{Code::busy, errno}
                                                        : io_failure()};
    int duplicate = posix::open_at(outbox.value.get(), ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (duplicate < 0)
        return {io_failure()};
    auto* stream = ::fdopendir(duplicate);
    if (!stream) {
        auto failure = io_failure();
        (void)::close(duplicate);
        return {failure};
    }
    bool found = false;
    int error = 0;
    for (;;) {
        errno = 0;
        auto* item = ::readdir(stream);
        if (!item) {
            error = errno;
            break;
        }
        if (std::string_view(item->d_name).ends_with(".json")) {
            found = true;
            break;
        }
    }
    if (::closedir(stream) != 0 && !error)
        error = errno;
    return error ? Outcome<bool>{io_failure(error)} : Outcome<bool>{{}, found};
}
Outcome<bool> resident_evidence(std::string root, bool include_archive) noexcept {
    auto core = persistence::directory(transfer::move(root), false);
    if (!core.failure.ok() || !core.value.valid())
        return {core.failure, false};
    auto head = entry_exists(core.value.get(), head_name);
    if (!head.failure.ok() || head.value)
        return head;
    auto generations = generation_exists(core.value.get());
    if (!generations.failure.ok() || generations.value)
        return generations;
    auto legacy = legacy_exists(core.value.get());
    if (!legacy.failure.ok() || legacy.value || !include_archive)
        return legacy;
    return archive_evidence(core.value.get());
}
Result join_existing(int directory, Result value) noexcept {
    if (!value.failure.ok() || !value.key)
        return value;
    if (::fsync(directory) != 0)
        return {io_failure(errno, Extent::unknown), {}};
    return value;
}
Result create_key(int directory) noexcept {
    if (::fchmod(directory, 0700) != 0)
        return {io_failure(), {}};
    fern::Cleansed secret(Hash{});
    if (RAND_bytes(secret.value.data(), secret.value.size()) != 1)
        return {{Code::unavailable}, {}};
    fern::Cleansed encoded(std::array<unsigned char, 45>{});
    if (EVP_EncodeBlock(encoded.value.data(), secret.value.data(), secret.value.size()) != 44)
        return {{Code::unavailable}, {}};
    for (auto it = encoded.value.begin(); it != encoded.value.end(); ++it) {
        auto ch = *it;
        if (ch == '+')
            *it = '-';
        else if (ch == '/')
            *it = '_';
    }
    auto nonce = random_hash();
    if (!nonce.failure.ok())
        return {nonce.failure, {}};
    auto temporary = "." + std::string(key_name) + "." + hex(nonce.value) + ".tmp";
    Descriptor output(posix::open_at(directory, temporary.c_str(),
                                     O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
    if (!output.valid())
        return {io_failure(), {}};
    std::optional<Failure> failure;
    if (!write_all(output.get(), std::span(encoded.value).first(44), 0) ||
        ::fsync(output.get()) != 0)
        failure.emplace(io_failure());
    if (auto error = output.close(); error && !failure)
        failure.emplace(io_failure(error));
    bool linked = false;
    if (!failure) {
        // Never replace an existing deployment key. A concurrent portable or
        // native winner is read back after joining the directory receipt.
        if (::linkat(directory, temporary.c_str(), directory, key_name, 0) == 0)
            linked = true;
        else if (errno != EEXIST)
            failure.emplace(io_failure());
    }
    int cleanup = 0;
    if (::unlinkat(directory, temporary.c_str(), 0) != 0 && errno != ENOENT)
        cleanup = errno;
    if (failure.has_value()) {
        failure->cleanup = cleanup;
        return {*failure, {}};
    }
    if (::fsync(directory) != 0)
        return {{Code::io, errno, Extent::unknown, cleanup}, {}};
    if (cleanup)
        return {{Code::cleanup, 0, linked ? Extent::committed : Extent::not_applied, cleanup}, {}};
    auto winner = read_key(directory);
    if (winner.failure.ok() && !winner.key)
        return {missing_key(), {}};
    return winner;
}
}
Result resolve(std::string root, Policy policy) noexcept {
    if (root.empty() || root.find('\0') != root.npos)
        return {{Code::invalid}, {}};
    if (policy == Policy::inspect_empty_journal) {
        auto evidence = resident_evidence(root, false);
        if (!evidence.failure.ok())
            return {evidence.failure, {}};
        if (!evidence.value)
            return {};
        policy = Policy::require_existing;
    }
    auto directory = security_directory(root, false);
    if (!directory.failure.ok())
        return {directory.failure, {}};
    auto existing = read_key(directory.value.get());
    if (!existing.failure.ok())
        return existing;
    if (existing.key)
        return policy == Policy::create_if_pristine
                   ? join_existing(directory.value.get(), transfer::move(existing))
                   : transfer::move(existing);
    if (policy == Policy::require_existing)
        return {missing_key(), {}};
    // Resident journal and archive share this key. Neither may rekey an
    // existing encrypted resident deployment when the other's evidence exists.
    auto evidence = resident_evidence(root, true);
    if (!evidence.failure.ok())
        return {evidence.failure, {}};
    if (evidence.value) {
        // A concurrent winner may have created the key immediately before
        // publishing its first resident record. Reinspect, never rotate.
        auto reopened = security_directory(root, false);
        if (!reopened.failure.ok())
            return {reopened.failure, {}};
        auto winner = read_key(reopened.value.get());
        if (!winner.failure.ok())
            return winner;
        return winner.key ? join_existing(reopened.value.get(), transfer::move(winner))
                          : Result{missing_key(), {}};
    }
    auto writable = security_directory(transfer::move(root), true);
    if (!writable.failure.ok())
        return {writable.failure, {}};
    auto winner = read_key(writable.value.get());
    if (!winner.failure.ok())
        return winner;
    if (winner.key)
        return join_existing(writable.value.get(), transfer::move(winner));
    return create_key(writable.value.get());
}
}
