#pragma once
#include "../include/pal_native/interop/posix/open/flags.hpp"
#include "../include/pal_native/interop/posix/open/file.hpp"
#include "../include/pal_native/drain.hpp"
#include "../include/pal_native/transfer.hpp"
#include "snapshot_exact_io.hpp"

namespace pal::native_v1::execution::snapshots::files {
// Sidecars retain their own staging files through acknowledgement. Only host
// copies, never links into a writable plugin tree, may enter the L1 ledger.
struct AdoptBatch {
    std::string runtime, provider;
    std::vector<Ref> expected;
};
struct RetractBatch {
    std::string runtime;
    std::vector<Ref> files;
};

inline Failure retract_files(RetractBatch request) noexcept {
    std::optional<Failure> last_failure;
    auto root = std::exchange(request.runtime, {});
    for (auto item : transfer::Drain{transfer::move(request).files}) {
        auto result = exact_io::retire(root, transfer::move(item));
        if (!result.failure.ok())
            last_failure.emplace(result.failure);
    }
    return last_failure.value_or(Failure{});
}

inline Outcome<Ref> copy_staged(int directory, int target, std::string root,
                                Ref expected) noexcept {
    if (!valid_identity(expected.id))
        return {{FileCode::invalid, FileStage::identity}};
    Descriptor input(::pal::native_v1::posix::open_at(
        directory, (expected.id + ".txt").c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW));
    if (input.get() < 0)
        return {system_failure(FileStage::source_open)};
    struct stat st{};
    if (::fstat(input.get(), &st))
        return {system_failure(FileStage::source_open)};
    if (!S_ISREG(st.st_mode) || st.st_nlink != 1 || st.st_uid != ::geteuid() ||
        (st.st_mode & 0777) != 0400 || st.st_size < 0 ||
        static_cast<std::uint64_t>(st.st_size) != expected.size)
        return {{FileCode::invalid, FileStage::source_range}};
    Descriptor output_dir(posix::duplicate_cloexec(target, 3));
    if (output_dir.get() < 0)
        return {system_failure(FileStage::directory)};
    auto planned = expected.size;
    auto output = OpenWriter::open_in(transfer::move(output_dir),
                                      {transfer::move(root), std::exchange(expected.id, {}),
                                       std::exchange(expected.origin, {}),
                                       transfer::move(expected).coverage});
    if (!output.failure.ok())
        return {output.failure};
    auto cancel = [](Writer writer, Failure fail) -> Outcome<Ref> {
        auto cleanup = OpenWriter::abort(transfer::move(writer));
        if (!cleanup.ok())
            fail.cleanup_error = cleanup.system_error ? cleanup.system_error : EIO;
        return {fail};
    };
    for (auto left = planned; left;) {
        std::string buf(static_cast<std::size_t>(std::min<std::uint64_t>(left, 65536)), '\0');
        auto n = ::read(input.get(), buf.data(), buf.size());
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return cancel(transfer::move(output).value,
                          system_failure(FileStage::source_read, n == 0 ? EIO : errno));
        buf.resize(static_cast<std::size_t>(n));
        if (auto failure = output.value->write_chunk(buf); !failure.ok())
            return {failure};
        left -= static_cast<std::uint64_t>(n);
    }
    if (auto err = input.close())
        return cancel(transfer::move(output).value, system_failure(FileStage::source_close, err));
    return OpenWriter::finish(transfer::move(output).value);
}

inline Outcome<RetractBatch> adopt_files(AdoptBatch batch) noexcept {
    if (batch.provider.empty() || batch.provider == "." || batch.provider == ".." ||
        batch.provider.find('/') != std::string::npos ||
        batch.provider.find('\0') != std::string::npos || batch.expected.empty() ||
        batch.expected.size() > 64)
        return {{FileCode::invalid, FileStage::identity}};
    // Bound one attachment's transfer even if its claim includes a sparse file.
    std::uint64_t available = 256ull * 1024 * 1024;
    for (auto ref = batch.expected.cbegin(); ref != batch.expected.cend(); ++ref) {
        if (ref->size > available)
            return {{FileCode::overflow, FileStage::source_range}};
        available -= ref->size;
    }
    constexpr int flags = O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW | O_RDONLY;
    auto owned = exact_io::open_directory(batch.runtime);
    if (!owned.failure.ok())
        return {owned.failure};
    Descriptor base(::pal::native_v1::posix::open_at(owned.value.get(), "sidecars", flags));
    if (base.get() < 0)
        return {system_failure(FileStage::directory)};
    Descriptor state(::pal::native_v1::posix::open_at(base.get(), batch.provider.c_str(), flags));
    if (state.get() < 0)
        return {system_failure(FileStage::directory)};
    Descriptor data(::pal::native_v1::posix::open_at(state.get(), "data", flags));
    if (data.get() < 0)
        return {system_failure(FileStage::directory)};
    Descriptor staged(::pal::native_v1::posix::open_at(data.get(), "result-snapshots", flags));
    if (staged.get() < 0)
        return {system_failure(FileStage::directory)};
    if (::mkdirat(owned.value.get(), "data", 0700) && errno != EEXIST)
        return {system_failure(FileStage::directory)};
    Descriptor host(::pal::native_v1::posix::open_at(owned.value.get(), "data", flags));
    if (host.get() < 0 || (::mkdirat(host.get(), "result-snapshots", 0700) && errno != EEXIST))
        return {system_failure(FileStage::directory)};
    Descriptor target(::pal::native_v1::posix::open_at(host.get(), "result-snapshots", flags));
    if (target.get() < 0)
        return {system_failure(FileStage::directory)};
    RetractBatch receipt{batch.runtime, {}};
    receipt.files.reserve(batch.expected.size());
    auto refuse = [](RetractBatch receipt, Failure failure) -> Outcome<RetractBatch> {
        auto cleanup = retract_files(transfer::move(receipt));
        if (!cleanup.ok())
            failure.cleanup_error = cleanup.system_error ? cleanup.system_error : EIO;
        return {failure};
    };
    auto destination = batch.runtime + "/data/result-snapshots";
    for (auto ref : transfer::Drain{transfer::move(batch).expected}) {
        auto digest = std::exchange(ref.digest, {});
        auto saved = copy_staged(staged.get(), target.get(), destination, transfer::move(ref));
        if (!saved.failure.ok())
            return refuse(transfer::move(receipt), saved.failure);
        receipt.files.push_back(transfer::move(saved).value);
        if (receipt.files.back().digest != digest)
            return refuse(transfer::move(receipt), {FileCode::invalid, FileStage::digest});
    }
    return {{}, transfer::move(receipt)};
}
}
