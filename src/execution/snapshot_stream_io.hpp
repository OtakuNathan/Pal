#pragma once
#include "../include/pal_native/interop/posix/open/file.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "snapshot_file_io.hpp"

namespace pal::native_v1::execution::snapshots::files {
struct StreamRange {
    std::string label, path;
    std::uint64_t begin, end;
};
struct DecodedChunk {
    std::string text, trailing;
};
// Value-to-value UTF-8 replacement. An incomplete *valid* prefix is returned
// as at most three trailing bytes; the next chunk supplies the rest. Invalid
// prefixes consume exactly their maximal valid subpart, matching Python's
// errors="replace" boundary behavior without a persistent decoder object.
inline DecodedChunk replace_utf8(std::string input, bool final) {
    DecodedChunk result;
    constexpr std::string_view replacement = "\xef\xbf\xbd";
    std::size_t copied = 0, valid_end = input.size();
    bool changed = false;
    auto invalid = [out = &result.text, input = std::string_view(input), changed = &changed,
                    copied = &copied, replacement](std::size_t index, std::size_t count) {
        if (!*changed) {
            out->reserve(input.size());
            *changed = true;
        }
        out->append(input, *copied, index - *copied);
        out->append(replacement);
        *copied = index + count;
    };
    for (std::size_t index = 0; index < input.size();) {
        auto lead = static_cast<unsigned char>(input[index]);
        if (lead < 0x80) {
            ++index;
            continue;
        }
        std::size_t count = lead >= 0xc2 && lead <= 0xdf   ? 2
                            : lead >= 0xe0 && lead <= 0xef ? 3
                            : lead >= 0xf0 && lead <= 0xf4 ? 4
                                                           : 0;
        if (!count) {
            invalid(index, 1);
            ++index;
            continue;
        }
        std::size_t offset = 1;
        for (; offset < count && offset < input.size() - index; ++offset) {
            auto value = static_cast<unsigned char>(input[index + offset]);
            bool valid = value >= 0x80 && value <= 0xbf;
            if (offset == 1)
                valid = valid && (lead != 0xe0 || value >= 0xa0) &&
                        (lead != 0xed || value <= 0x9f) && (lead != 0xf0 || value >= 0x90) &&
                        (lead != 0xf4 || value <= 0x8f);
            if (!valid)
                break;
        }
        if (offset == count)
            index += count;
        else if (offset == input.size() - index && !final) {
            result.trailing.assign(input.substr(index));
            valid_end = index;
            break;
        } else {
            invalid(index, offset);
            index += offset;
        }
    }
    // The usual valid UTF-8 path transfers the original allocation. Only
    // malformed subparts allocate and copy a replacement representation.
    if (!changed) {
        input.resize(valid_end);
        result.text.assign(transfer::move(input));
    } else
        result.text.append(input, copied, valid_end - copied);
    return result;
}
inline Opened fail_stream(Writer writer, Failure failure) noexcept {
    auto cleanup = OpenWriter::abort(transfer::move(writer));
    if (!cleanup.ok())
        failure.cleanup_error = cleanup.system_error ? cleanup.system_error : EIO;
    return {failure};
}
inline Opened append_streams(Writer writer, std::vector<StreamRange> streams) {
    if (!writer)
        return {{FileCode::invalid, FileStage::source_open}};
    constexpr std::size_t chunk_size = 256 * 1024;
    std::vector<char> buffer(chunk_size);
    for (auto stream = streams.begin(); stream != streams.end(); ++stream) {
        if (stream->end < stream->begin ||
            stream->end > static_cast<std::uint64_t>(std::numeric_limits<off_t>::max()) ||
            stream->path.find('\0') != std::string::npos)
            return fail_stream(std::exchange(writer, {}),
                               {FileCode::invalid, FileStage::source_range});
        if (auto status = writer->write_chunk(std::exchange(stream->label, {}) + ":\n");
            !status.ok())
            return {status};
        Descriptor source(
            ::pal::native_v1::posix::open_file(stream->path.c_str(), O_RDONLY | O_CLOEXEC));
        if (source.get() < 0)
            return fail_stream(std::exchange(writer, {}), system_failure(FileStage::source_open));
        std::string trailing;
        for (auto offset = stream->begin; offset < stream->end;) {
            auto requested = std::min<std::uint64_t>(buffer.size(), stream->end - offset);
            auto got = ::pread(source.get(), buffer.data(), static_cast<std::size_t>(requested),
                               static_cast<off_t>(offset));
            if (got < 0 && errno == EINTR)
                continue;
            if (got < 0)
                return fail_stream(std::exchange(writer, {}),
                                   system_failure(FileStage::source_read));
            if (!got)
                return fail_stream(std::exchange(writer, {}),
                                   system_failure(FileStage::source_read, EIO));
            offset += static_cast<std::uint64_t>(got);
            trailing.append(buffer.data(), static_cast<std::size_t>(got));
            auto decoded = replace_utf8(std::exchange(trailing, {}), false);
            trailing.assign(std::exchange(decoded.trailing, {}));
            if (auto status = writer->write_chunk(decoded.text); !status.ok())
                return {status};
        }
        if (auto error = source.close())
            return fail_stream(std::exchange(writer, {}),
                               system_failure(FileStage::source_close, error));
        auto tail = replace_utf8(transfer::move(trailing), true);
        tail.text.push_back('\n');
        if (auto status = writer->write_chunk(tail.text); !status.ok())
            return {status};
    }
    return {{}, transfer::move(writer)};
}
struct PreviewChunks {
    std::string head, tail;
    bool omitted = false;
};
inline Outcome<std::string> preview_bytes(int descriptor, std::uint64_t offset,
                                          std::uint64_t count) {
    if (count > std::string{}.max_size() ||
        offset > static_cast<std::uint64_t>(std::numeric_limits<off_t>::max()) ||
        count > static_cast<std::uint64_t>(std::numeric_limits<off_t>::max()) - offset)
        return {{FileCode::overflow, FileStage::preview_size}};
    std::string bytes(static_cast<std::size_t>(count), '\0');
    std::size_t done = 0;
    while (done < bytes.size()) {
        auto requested = std::min(bytes.size() - done, static_cast<std::size_t>(SSIZE_MAX));
        auto got =
            ::pread(descriptor, bytes.data() + done, requested, static_cast<off_t>(offset + done));
        if (got < 0 && errno == EINTR)
            continue;
        if (got < 0)
            return {system_failure(FileStage::preview_read)};
        if (!got)
            return {system_failure(FileStage::preview_read, EIO)};
        done += static_cast<std::size_t>(got);
    }
    return {{}, replace_utf8(transfer::move(bytes), true).text};
}
inline Outcome<PreviewChunks> preview_snapshot(std::string root, Ref ref, std::uint64_t budget) {
    if (!valid_identity(ref.id) || ref.path != root + "/" + ref.id + ".txt")
        return {{FileCode::invalid, FileStage::preview_open}};
    Descriptor directory(::pal::native_v1::posix::open_file(
        root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (directory.get() < 0)
        return {system_failure(FileStage::directory)};
    auto name = ref.id + ".txt";
    Descriptor file(::pal::native_v1::posix::open_at(directory.get(), name.c_str(),
                                                     O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
    if (file.get() < 0)
        return {system_failure(FileStage::preview_open)};
    struct stat details{};
    if (::fstat(file.get(), &details) != 0)
        return {system_failure(FileStage::preview_size)};
    if (!S_ISREG(details.st_mode) || details.st_size < 0 ||
        static_cast<std::uint64_t>(details.st_size) != ref.size)
        return {{FileCode::invalid, FileStage::preview_size}};
    bool omitted = ref.size > budget;
    auto head = preview_bytes(file.get(), 0, omitted ? budget / 2 : ref.size);
    if (!head.failure.ok())
        return {head.failure};
    auto tail = omitted ? preview_bytes(file.get(), ref.size - budget / 2, budget / 2)
                        : Outcome<std::string>{};
    if (!tail.failure.ok())
        return {tail.failure};
    if (auto error = file.close())
        return {system_failure(FileStage::preview_close, error)};
    return {{}, {transfer::move(head).value, transfer::move(tail).value, omitted}};
}

}
