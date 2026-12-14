#include "pal_native/archive_range.hpp"
#include "io.hpp"
#include "archive_json.hpp"
#include <array>
#include <cstring>
#include <set>
#if defined(PAL_NATIVE_REQUIRE_MANIFEST_NOEXCEPT) && (defined(__EXCEPTIONS) || defined(_CPPUNWIND))
#error Archive range must compile without exceptions
#endif

namespace pal::native_v1::persistence::archive_range {
namespace {
using ::pal::native_v1::persistence::Descriptor;
using ::pal::native_v1::persistence::Failure;
using ::pal::native_v1::persistence::Outcome;
constexpr std::size_t anchor_limit = 4096, chunk_size = 65536;
constexpr std::uint64_t offset_limit =
    static_cast<std::uint64_t>(std::numeric_limits<off_t>::max());
Receipt refused(Code code, int system = 0, Extent extent = Extent::not_applied,
                std::uint64_t written = 0) noexcept {
    return {code, extent, system, written, {}};
}
Receipt failure(Failure value) noexcept {
    using StorageCode = ::pal::native_v1::persistence::Code;
    return refused(value.code == StorageCode::busy          ? Code::busy
                   : value.code == StorageCode::invalid     ? Code::invalid
                   : value.code == StorageCode::unavailable ? Code::unavailable
                                                            : Code::io,
                   value.system);
}
bool valid_day(std::string_view value) noexcept {
    if (value == "undated")
        return true;
    if (value.size() != 10 || value[4] != '-' || value[7] != '-')
        return false;
    for (std::size_t i = 0; i < value.size(); ++i)
        if (i != 4 && i != 7 && (value[i] < '0' || value[i] > '9'))
            return false;
    return true;
}
bool valid_digest(std::string_view value) noexcept {
    return value.size() == 64 && std::ranges::all_of(value, [](char c) {
               return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
           });
}
Outcome<Descriptor> archive_directory(std::string root, bool write) noexcept {
    using StorageCode = ::pal::native_v1::persistence::Code;
    if (root.empty() || root.find('\0') != std::string::npos)
        return {{StorageCode::invalid}};
    Descriptor parent(::open(root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (!parent.valid())
        return errno == ENOENT && !write ? Outcome<Descriptor>{}
                                         : Outcome<Descriptor>{io_failure()};
    auto data = open_child(parent.get(), "data", write);
    if (!data.failure.ok() || !data.value.valid())
        return data;
    auto archive = open_child(data.value.get(), "conversation-history", write);
    if (!archive.failure.ok() || !archive.value.valid())
        return archive;
    if (::flock(archive.value.get(), (write ? LOCK_EX : LOCK_SH) | LOCK_NB) != 0)
        return errno == EWOULDBLOCK || errno == EAGAIN
                   ? Outcome<Descriptor>{{StorageCode::busy, errno}}
                   : Outcome<Descriptor>{io_failure()};
    if (write && ::fchmod(archive.value.get(), 0700) != 0)
        return {io_failure()};
    return archive;
}
Stamp stamp(Fingerprint value) noexcept {
    return {value.device, value.inode,    value.size, value.mseconds,
            value.mnano,  value.cseconds, value.cnano};
}
// Local stack-only read; the offset is checked against the opened extent.
bool read_at(int fd, std::span<unsigned char> bytes, std::uint64_t offset) noexcept {
    std::size_t done = 0;
    while (done != bytes.size()) {
        auto got = ::pread(fd, bytes.data() + done, bytes.size() - done,
                           static_cast<off_t>(offset + done));
        if (got < 0 && errno == EINTR)
            continue;
        if (got <= 0) {
            if (!got)
                errno = EIO;
            return false;
        }
        done += static_cast<std::size_t>(got);
    }
    return true;
}
Receipt boundary(int fd, std::optional<Stamp> identity, std::uint64_t end) noexcept {
    std::array<unsigned char, anchor_limit> buffer{};
    auto count = static_cast<std::size_t>(std::min<std::uint64_t>(anchor_limit, end));
    auto bytes = std::span(buffer).first(count);
    if (count && !read_at(fd, bytes, end - count))
        return refused(Code::io, errno);
    auto hashed = sha256(bytes);
    if (!hashed.failure.ok())
        return refused(Code::digest_unavailable);
    Receipt result;
    result.boundary = {identity, hex(hashed.value), !count || bytes.back() == '\n'};
    return result;
}
Receipt current_boundary(int fd) noexcept {
    auto info = fingerprint(fd, 0);
    if (!info.failure.ok())
        return failure(info.failure);
    return boundary(fd, stamp(info.value), info.value.size);
}
Receipt probe_opened(int dir, std::string day) noexcept {
    if (dir < 0)
        return boundary(-1, {}, 0);
    auto name = std::move(day) + ".jsonl";
    Descriptor file(::openat(dir, name.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    if (!file.valid())
        return errno == ENOENT ? boundary(-1, {}, 0) : refused(Code::io, errno);
    return current_boundary(file.get());
}

Receipt validate_partition(Partition& value, bool author = false) noexcept {
    if (!valid_day(value.day) || !value.base.complete || !valid_digest(value.base.anchor) ||
        (!author && !valid_digest(value.digest)) || value.content.empty() ||
        value.content.back() != '\n')
        return refused(Code::invalid);
    auto start = value.base.stamp ? value.base.stamp->size : 0;
    if (start > offset_limit || value.content.size() > offset_limit - start)
        return refused(Code::invalid);
    auto hashed = sha256(std::span(reinterpret_cast<unsigned char const*>(value.content.data()),
                                   value.content.size()));
    if (!hashed.failure.ok())
        return refused(Code::digest_unavailable);
    auto digest = hex(hashed.value);
    if (author)
        value.digest = std::move(digest);
    else if (digest != value.digest)
        return refused(Code::invalid);
    if (!start) {
        auto empty = boundary(-1, {}, 0);
        if (empty.code != Code::ok)
            return empty;
        if (empty.boundary.anchor != value.base.anchor)
            return refused(Code::invalid);
    }
    return {};
}
Receipt publish_opened(int dir, Partition value) noexcept {
    auto start = value.base.stamp ? value.base.stamp->size : 0;
    auto end = start + value.content.size();
    auto name = value.day + ".jsonl";
    Descriptor file(::openat(dir, name.c_str(), O_RDWR | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    if (!file.valid()) {
        if (errno != ENOENT)
            return refused(Code::io, errno);
        if (value.base.stamp)
            return refused(Code::conflict);
        file = Descriptor(
            ::openat(dir, name.c_str(), O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
        if (!file.valid())
            return refused(errno == EEXIST ? Code::conflict : Code::io, errno);
    }
    auto info = fingerprint(file.get(), 0);
    if (!info.failure.ok())
        return failure(info.failure);
    auto actual = stamp(info.value);
    if (actual.size < start)
        return refused(Code::conflict);
    if (value.base.stamp &&
        (actual.device != value.base.stamp->device || actual.inode != value.base.stamp->inode ||
         (actual.size == start && actual != *value.base.stamp)))
        return refused(Code::conflict);
    auto prefix = boundary(file.get(), {}, start);
    if (prefix.code != Code::ok)
        return prefix;
    if (prefix.boundary.anchor != value.base.anchor || !prefix.boundary.complete)
        return refused(Code::conflict);
    // A resurrected already-complete task may precede later appends.
    // Verify only its exact range; never touch the later bytes.
    auto existing = std::min<std::uint64_t>(actual.size - start, value.content.size());
    std::array<unsigned char, chunk_size> buffer;
    std::uint64_t checked = 0;
    while (checked < existing) {
        auto count =
            static_cast<std::size_t>(std::min<std::uint64_t>(buffer.size(), existing - checked));
        if (!read_at(file.get(), std::span(buffer).first(count), start + checked))
            return refused(Code::io, errno);
        if (std::memcmp(buffer.data(), value.content.data() + checked, count) != 0)
            return refused(Code::conflict);
        checked += count;
    }
    std::uint64_t written = 0;
    while (existing + written < value.content.size()) {
        auto remaining = static_cast<std::size_t>(
            std::min<std::uint64_t>(chunk_size, value.content.size() - existing - written));
        auto count = ::pwrite(file.get(), value.content.data() + existing + written, remaining,
                              static_cast<off_t>(actual.size + written));
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            return refused(Code::io, count ? errno : EIO,
                           existing + written ? Extent::unknown : Extent::not_applied, written);
        written += static_cast<std::uint64_t>(count);
    }
    // A complete matching range is re-synchronized before acknowledging a
    // retry. No separate in-memory publication state can claim commitment.
    if (::fsync(file.get()) != 0 || ::fsync(dir) != 0)
        return refused(Code::io, errno, Extent::unknown, written);
    auto result = current_boundary(file.get());
    if (result.code != Code::ok)
        return refused(result.code, result.system, Extent::committed, written);
    if (!result.boundary.stamp || result.boundary.stamp->size < end ||
        (written && result.boundary.stamp->size != end) ||
        (result.boundary.stamp->size == end && !result.boundary.complete))
        return refused(Code::conflict, 0, Extent::unknown, written);
    if (auto error = file.close())
        return refused(Code::io, error, Extent::committed, written);
    result.extent = Extent::committed;
    result.written = written;
    return result;
}

Outcome<Descriptor> cursor_directory(std::string root, bool write) noexcept {
    Descriptor parent(::open(root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (!parent.valid())
        return errno == ENOENT && !write ? Outcome<Descriptor>{}
                                         : Outcome<Descriptor>{io_failure()};
    auto data = open_child(parent.get(), "data", write);
    if (!data.failure.ok() || !data.value.valid())
        return data;
    auto core = open_child(data.value.get(), "core", write);
    if (!core.failure.ok() || !core.value.valid())
        return core;
    return open_child(core.value.get(), "history-archive-cursors", write);
}
std::optional<std::uint64_t> natural(Json const& value) noexcept {
    if (value.is_number_unsigned())
        return value.get<std::uint64_t>();
    if (value.is_number_integer() && value.get<std::int64_t>() >= 0)
        return static_cast<std::uint64_t>(value.get<std::int64_t>());
    return {};
}
std::optional<std::int64_t> signed_number(Json const& value) noexcept {
    if (value.is_number_unsigned() &&
        value.get<std::uint64_t>() >
            static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
        return {};
    return value.is_number_integer() ? std::optional<std::int64_t>(value.get<std::int64_t>())
                                     : std::nullopt;
}
std::optional<Boundary> decode_cursor(Json value) noexcept {
    if (!value.is_object() || value.size() != 2 || !value.contains("schema_version") ||
        value["schema_version"] != 1 || !value.contains("boundary"))
        return {};
    auto const& fields = value["boundary"];
    if (!fields.is_array() || fields.size() != 3 || !fields[1].is_string() ||
        !fields[2].is_boolean())
        return {};
    auto anchor = fields[1].get<std::string>();
    if (!valid_digest(anchor))
        return {};
    Boundary result{{}, std::move(anchor), fields[2].get<bool>()};
    auto const& raw = fields[0];
    if (raw.is_null())
        return result;
    if (!raw.is_array() || raw.size() != 7)
        return {};
    auto device = natural(raw[0]), inode = natural(raw[1]), size = natural(raw[2]);
    auto ms = signed_number(raw[3]), mn = signed_number(raw[4]), cs = signed_number(raw[5]),
         cn = signed_number(raw[6]);
    if (!device || !inode || !size || !ms || !mn || !cs || !cn || *mn < 0 || *mn >= 1000000000 ||
        *cn < 0 || *cn >= 1000000000)
        return {};
    result.stamp = Stamp{*device, *inode, *size, *ms, *mn, *cs, *cn};
    return result;
}
Outcome<std::optional<Boundary>> read_cursor(std::string root, std::string day) noexcept {
    auto directory = cursor_directory(std::move(root), false);
    if (!directory.failure.ok() || !directory.value.valid())
        return {directory.failure, {}};
    auto name = std::move(day) + ".json";
    Descriptor file(::openat(directory.value.get(), name.c_str(),
                             O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    if (!file.valid())
        return errno == ENOENT ? Outcome<std::optional<Boundary>>{}
                               : Outcome<std::optional<Boundary>>{io_failure()};
    auto info = fingerprint(file.get(), 0);
    if (!info.failure.ok())
        return {info.failure};
    // Fixed generated schema: the actual cursor contains no body data and
    // is less than 300 bytes. Refuse malformed/oversized control records.
    if (!info.value.size || info.value.size > 4096)
        return {{::pal::native_v1::persistence::Code::invalid}};
    Bytes bytes(info.value.size);
    if (!read_at(file.get(), bytes, 0))
        return {io_failure()};
    auto parsed = decode_cursor(Json::parse(bytes, nullptr, false));
    if (!parsed)
        return {{::pal::native_v1::persistence::Code::invalid}};
    return {{}, std::move(parsed)};
}
struct DailyLine {
    bool valid;
    std::optional<RecordKey> key{};
    DailyLine(bool value) : valid(value) {}
    explicit operator bool() const noexcept {
        return valid;
    }
};
DailyLine daily_line(std::string_view line, std::string_view day, bool header,
                     bool extract_key) noexcept {
    // Python's historical binary reader accepted a UTF-8 BOM. The normal
    // journal writer omits it, but retain that cold-adoption compatibility.
    if (line.starts_with("\xef\xbb\xbf"))
        line.remove_prefix(3);
    if (!valid_utf8(line))
        return false;
    std::optional<std::string_view> type, schema, kind, date, source, identity;
    std::size_t i = 0;
    archive_json::space(line, i);
    if (i == line.size() || line[i++] != '{')
        return false;
    archive_json::space(line, i);
    for (;;) {
        auto key_start = i;
        if (!archive_json::string_end(line, i))
            return false;
        auto key = Json::parse(line.substr(key_start, i - key_start), nullptr, false);
        if (!key.is_string())
            return false;
        archive_json::space(line, i);
        if (i == line.size() || line[i++] != ':')
            return false;
        archive_json::space(line, i);
        auto begin = i;
        if (!archive_json::value_end(line, i))
            return false;
        auto field = line.substr(begin, i - begin);
        auto const& name = key.get_ref<std::string const&>();
        if (name == "type")
            type = field;
        else if (name == "schema_version")
            schema = field;
        else if (name == "kind")
            kind = field;
        else if (name == "date")
            date = field;
        else if (name == "conversation_id")
            source = field;
        else if (name == "message_id")
            identity = field;
        archive_json::space(line, i);
        if (i == line.size())
            return false;
        if (line[i] == '}') {
            ++i;
            break;
        }
        if (line[i++] != ',')
            return false;
        archive_json::space(line, i);
    }
    archive_json::space(line, i);
    if (i != line.size() || !type)
        return false;
    auto equals = [](std::optional<std::string_view> field, std::string_view expected) {
        return field && Json::parse(*field, nullptr, false) == expected;
    };
    if (header)
        return equals(type, "header") && schema && Json::parse(*schema, nullptr, false) == 2 &&
               equals(kind, "daily_dialogue") && equals(date, day);
    // The old reader only needed hashable identity values. All JSON scalars
    // satisfy that contract; arrays/objects do not. No identity table is built.
    auto scalar = [](std::optional<std::string_view> field) {
        return field && !field->empty() && field->front() != '[' && field->front() != '{';
    };
    DailyLine result = equals(type, "message") && scalar(source) && scalar(identity);
    if (result && extract_key) {
        auto first = Json::parse(*source, nullptr, false),
             second = Json::parse(*identity, nullptr, false);
        if (first.is_string() && second.is_string())
            result.key.emplace(first.get<std::string>(), second.get<std::string>());
    }
    return result;
}
MembershipReceipt scan_daily_file(int fd, std::uint64_t size, std::string day, bool membership,
                                  std::set<RecordKey> pending = {}) noexcept {
    std::array<unsigned char, chunk_size> buffer;
    std::string partial;
    bool header = true;
    auto consume = [&](std::string_view row) {
        auto line = daily_line(row, day, header, membership);
        if (!line)
            return false;
        if (line.key)
            pending.erase(*line.key);
        header = false;
        return true;
    };
    for (std::uint64_t offset = 0; offset < size;) {
        auto count =
            static_cast<std::size_t>(std::min<std::uint64_t>(buffer.size(), size - offset));
        auto bytes = std::span(buffer).first(count);
        if (!read_at(fd, bytes, offset))
            return {refused(Code::io, errno), false};
        offset += count;
        std::string_view chunk(reinterpret_cast<char const*>(bytes.data()), bytes.size());
        while (!chunk.empty()) {
            auto newline = chunk.find('\n');
            if (newline == std::string_view::npos) {
                partial.append(chunk);
                break;
            }
            auto row = chunk.substr(0, newline);
            if (!partial.empty()) {
                partial.append(row);
                if (!consume(partial))
                    return {refused(Code::invalid), false};
                partial.clear();
            } else if (!consume(row))
                return {refused(Code::invalid), false};
            chunk.remove_prefix(newline + 1);
        }
    }
    // Membership uses the historical reader's complete-line authority.
    // A torn trailing line is never treated as coverage, but earlier rows remain valid.
    if (!membership && !partial.empty())
        return {refused(Code::incomplete), false};
    if (!membership && header)
        return {refused(Code::invalid), false};
    return {{}, !header && pending.empty()};
}
Receipt validate_daily_file(int fd, std::uint64_t size, std::string_view day) noexcept {
    return scan_daily_file(fd, size, std::string(day), false).receipt;
}
Failure write_cursor(int dir, std::string day, Boundary value) noexcept {
    using StorageCode = ::pal::native_v1::persistence::Code;
    if (!value.stamp || !value.complete)
        return {StorageCode::invalid};
    auto s = *value.stamp;
    auto payload = Json{
        {"schema_version", 1},
        {"boundary",
         Json::array(
             {Json::array({s.device, s.inode, s.size, s.mseconds, s.mnano, s.cseconds, s.cnano}),
              std::move(value.anchor),
              true})}}.dump();
    auto nonce = random_hash();
    if (!nonce.failure.ok())
        return nonce.failure;
    auto name = std::move(day) + ".json";
    auto temporary = "." + name + "." + hex(nonce.value) + ".tmp";
    Descriptor output(::openat(dir, temporary.c_str(),
                               O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
    if (!output.valid())
        return io_failure();
    Failure result;
    if (!write_all(
            output.get(),
            std::span(reinterpret_cast<unsigned char const*>(payload.data()), payload.size()), 0) ||
        ::fsync(output.get()) != 0)
        result = io_failure();
    if (auto error = output.close(); error && result.ok())
        result = io_failure(error);
    if (result.ok() && ::renameat(dir, temporary.c_str(), dir, name.c_str()) != 0)
        result = io_failure();
    if (!result.ok()) {
        if (::unlinkat(dir, temporary.c_str(), 0) != 0 && errno != ENOENT)
            result.cleanup = errno;
        return result;
    }
    if (::fsync(dir) != 0)
        return io_failure();
    return {};
}
}
MembershipReceipt verify_membership(MembershipQuery value) noexcept {
    std::set<std::string> days;
    for (auto const& day : value.days) {
        if (!valid_day(day.day) || day.keys.empty() || !days.insert(day.day).second)
            return {refused(Code::invalid), false};
        for (auto const& key : day.keys)
            if (!valid_utf8(key.first) || !valid_utf8(key.second))
                return {refused(Code::invalid), false};
    }
    if (value.days.empty())
        return {{}, true};
    auto opened = archive_directory(std::move(value.root), false);
    if (!opened.failure.ok())
        return {failure(opened.failure), false};
    if (!opened.value.valid())
        return {{}, false};
    for (auto& day : value.days) {
        auto name = day.day + ".jsonl";
        Descriptor file(::openat(opened.value.get(), name.c_str(),
                                 O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
        if (!file.valid())
            return {errno == ENOENT ? Receipt{} : refused(Code::io, errno), false};
        auto first = fingerprint(file.get(), 0);
        if (!first.failure.ok())
            return {failure(first.failure), false};
        auto checked = scan_daily_file(file.get(), first.value.size, std::move(day.day), true,
                                       {day.keys.begin(), day.keys.end()});
        if (checked.receipt.code != Code::ok)
            return checked;
        auto last = fingerprint(file.get(), 0);
        if (!last.failure.ok())
            return {failure(last.failure), false};
        if (stamp(first.value) != stamp(last.value))
            return {refused(Code::conflict), false};
        // Rejoin the named file, not merely a descriptor that may have become
        // detached by a non-cooperating rename during this read.
        Descriptor named(::openat(opened.value.get(), name.c_str(),
                                  O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
        if (!named.valid())
            return {refused(errno == ENOENT ? Code::conflict : Code::io, errno), false};
        auto current = fingerprint(named.get(), 0);
        if (!current.failure.ok())
            return {failure(current.failure), false};
        if (stamp(first.value) != stamp(current.value))
            return {refused(Code::conflict), false};
        if (!checked.covered)
            return checked;
    }
    return {{}, true};
}

Receipt probe(Probe value) noexcept {
    if (!valid_day(value.day))
        return refused(Code::invalid);
    auto opened = archive_directory(std::move(value.root), false);
    if (!opened.failure.ok())
        return failure(opened.failure);
    return probe_opened(opened.value.get(), std::move(value.day));
}
CursorProbe probe_cursor(Probe value) noexcept {
    if (!valid_day(value.day))
        return {refused(Code::invalid), false};
    auto opened = archive_directory(value.root, false);
    if (!opened.failure.ok())
        return {failure(opened.failure), false};
    auto result = probe_opened(opened.value.get(), value.day);
    if (result.code != Code::ok || !result.boundary.complete)
        return {std::move(result), false};
    if (!result.boundary.stamp || !result.boundary.stamp->size)
        return {std::move(result), true};
    auto prior = read_cursor(std::move(value.root), std::move(value.day));
    if (!prior.failure.ok())
        return {failure(prior.failure), false};
    auto known = prior.value && *prior.value == result.boundary;
    return {std::move(result), known};
}
Receipt prepare_boundary(Probe value) noexcept {
    if (!valid_day(value.day))
        return refused(Code::invalid);
    auto opened = archive_directory(value.root, false);
    if (!opened.failure.ok())
        return failure(opened.failure);
    if (!opened.value.valid())
        return boundary(-1, {}, 0);
    auto name = value.day + ".jsonl";
    Descriptor file(
        ::openat(opened.value.get(), name.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    if (!file.valid())
        return errno == ENOENT ? boundary(-1, {}, 0) : refused(Code::io, errno);
    auto current = current_boundary(file.get());
    if (current.code != Code::ok)
        return current;
    if (!current.boundary.complete)
        return refused(Code::incomplete);
    if (!current.boundary.stamp->size)
        return current;
    auto prior = read_cursor(value.root, value.day);
    if (!prior.failure.ok())
        return failure(prior.failure);
    if (prior.value && *prior.value == current.boundary)
        return current;
    auto checked = validate_daily_file(file.get(), current.boundary.stamp->size, value.day);
    if (checked.code != Code::ok)
        return checked;
    // Reopen the name under the same cooperative fence: an external editor
    // may have replaced the path during the scan. Do not adopt that revision.
    auto verified = probe_opened(opened.value.get(), std::move(value.day));
    if (verified.code != Code::ok)
        return verified;
    if (verified.boundary != current.boundary)
        return refused(Code::conflict);
    return current;
}
Receipt publish(Publish value) noexcept {
    Partition partition{std::move(value.day), std::move(value.base), std::move(value.digest),
                        std::move(value.content)};
    auto checked = validate_partition(partition);
    if (checked.code != Code::ok)
        return checked;
    auto opened = archive_directory(std::move(value.root), true);
    if (!opened.failure.ok())
        return failure(opened.failure);
    return publish_opened(opened.value.get(), std::move(partition));
}
std::vector<Proof> ValidatedBatch::proofs() const {
    std::vector<Proof> out;
    out.reserve(value_.partitions.size());
    for (auto const& part : value_.partitions)
        out.push_back({part.day, part.base, part.content.size(), part.digest});
    return out;
}
namespace {
std::optional<BatchReceipt> check_batch(PublishBatch& value, bool author) noexcept {
    for (std::size_t i = 0; i < value.partitions.size(); ++i) {
        auto checked = validate_partition(value.partitions[i], author);
        if (checked.code != Code::ok)
            return BatchReceipt{BatchStage::validation, i, std::move(checked), {}, 0};
        if (i && value.partitions[i - 1].day >= value.partitions[i].day)
            return BatchReceipt{BatchStage::validation, i, refused(Code::invalid), {}, 0};
    }
    return {};
}
}
std::variant<ValidatedBatch, BatchReceipt> validate_batch(PublishBatch value) noexcept {
    if (auto error = check_batch(value, false))
        return std::move(*error);
    return ValidatedBatch(std::move(value));
}
std::variant<ValidatedBatch, BatchReceipt> author_batch(PublishBatch value) noexcept {
    if (auto error = check_batch(value, true))
        return std::move(*error);
    return ValidatedBatch(std::move(value));
}
BatchReceipt publish_batch(PublishBatch value) noexcept {
    auto validated = validate_batch(std::move(value));
    if (auto* error = std::get_if<BatchReceipt>(&validated))
        return std::move(*error);
    return publish_validated(std::move(std::get<ValidatedBatch>(validated)));
}
BatchReceipt publish_validated(ValidatedBatch validated) noexcept {
    auto value = std::move(validated.value_);
    BatchReceipt out;
    if (value.partitions.empty())
        return out;
    auto directory = archive_directory(value.root, true);
    if (!directory.failure.ok())
        return {
            BatchStage::directory, 0, failure(directory.failure), {}, directory.failure.cleanup};
    auto cursors = cursor_directory(std::move(value.root), true);
    if (!cursors.failure.ok())
        return {BatchStage::directory, 0, failure(cursors.failure), {}, cursors.failure.cleanup};
    out.joined.reserve(value.partitions.size());
    for (auto& partition : value.partitions) {
        auto day = partition.day;
        auto end =
            (partition.base.stamp ? partition.base.stamp->size : 0) + partition.content.size();
        auto receipt = publish_opened(directory.value.get(), std::move(partition));
        if (receipt.code != Code::ok)
            return {BatchStage::range, out.joined.size(), std::move(receipt), std::move(out.joined),
                    0};
        if (receipt.boundary.stamp->size == end) {
            auto saved = write_cursor(cursors.value.get(), std::move(day), receipt.boundary);
            if (!saved.ok()) {
                auto refused_cursor = failure(saved);
                refused_cursor.extent = Extent::committed;
                refused_cursor.written = receipt.written;
                return {BatchStage::cursor, out.joined.size(), std::move(refused_cursor),
                        std::move(out.joined), saved.cleanup};
            }
        }
        out.joined.push_back(std::move(receipt));
    }
    out.index = out.joined.size();
    return out;
}
}
