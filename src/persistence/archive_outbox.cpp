#include "../include/pal_native/interop/posix/open/file.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "pal_native/archive_outbox.hpp"
#include "archive_layout.hpp"
#include "pal_native/archive_calendar.hpp"
#include "io.hpp"
#include "pal_native/drain.hpp"
#include "runtime_key.hpp"
#include "archive_json.hpp"
#include "../security/fernet.hpp"
#include "pal_native/static_flow.hpp"
#include <lease/lease.hpp>
#include <set>
#include <map>
#define SM_DEF "archive_admission.inc"
#include "jacquard/machine.hpp"
#if defined(PAL_NATIVE_REQUIRE_MANIFEST_NOEXCEPT) && (defined(__EXCEPTIONS) || defined(_CPPUNWIND))
#error Archive outbox must compile without exceptions
#endif

namespace pal::native_v1::persistence::archive_outbox {
namespace {
namespace fern = ::pal::native_v1::security::fernet;
using StorageCode = ::pal::native_v1::persistence::Code;
using ::pal::native_v1::persistence::Descriptor;
using ::pal::native_v1::persistence::Outcome;
using ::pal::native_v1::persistence::Failure;
constexpr std::string_view purpose = "pal_resident_history_outbox_v1";
constexpr auto envelope_limit =
    ((fern::max_wire_plaintext + fern::prefix_size + fern::block_size + fern::tag_size + 2) / 3) *
        4 +
    1024;
Receipt io(int error, Extent extent) noexcept {
    return {Code::io, extent, error, 0};
}
Receipt io(int error) noexcept {
    return io(error, Extent::not_applied);
}
Receipt failure(Failure value) noexcept {
    return {value.code == StorageCode::busy          ? Code::busy
            : value.code == StorageCode::invalid     ? Code::invalid
            : value.code == StorageCode::unavailable ? Code::unavailable
                                                     : Code::io,
            Extent::not_applied, value.system, value.cleanup};
}
Receipt crypto_failure(fern::Failure value) noexcept {
    return {value == fern::Failure::limit            ? Code::limit
            : value == fern::Failure::authentication ? Code::authentication
            : value == fern::Failure::unavailable    ? Code::unavailable
                                                     : Code::invalid};
}
bool valid_root(std::string_view root) noexcept {
    return !root.empty() && root.find('\0') == root.npos;
}
bool valid_name(std::string_view name) noexcept {
    return name.size() == 69 && name.ends_with(".json") &&
           std::ranges::all_of(name.substr(0, 64), [](char c) {
               return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
           });
}
using KeyRead = lease::access::shared_access<fern::Key const>;
struct OpenDirectories {
    int core, outbox;
};
struct Directory {
    Descriptor core, outbox;
    OpenDirectories view() const noexcept {
        return {core.get(), outbox.get()};
    }
};
Outcome<Directory> directory(std::string root, bool write, bool create) noexcept {
    if (!valid_root(root))
        return {{StorageCode::invalid}};
    Descriptor parent(::pal::native_v1::posix::open_file(root.c_str(), O_RDONLY | O_DIRECTORY |
                                                                           O_CLOEXEC | O_NOFOLLOW));
    if (!parent.valid())
        return errno == ENOENT && !create ? Outcome<Directory>{} : Outcome<Directory>{io_failure()};
    auto data = open_child(parent.get(), "data", create);
    if (!data.failure.ok() || !data.value.valid())
        return {data.failure};
    auto core = open_child(data.value.get(), "core", create);
    if (!core.failure.ok() || !core.value.valid())
        return {core.failure};
    auto outbox = open_child(core.value.get(), "history-outbox", create);
    if (!outbox.failure.ok() || !outbox.value.valid())
        return {outbox.failure};
    if (::flock(outbox.value.get(), (write ? LOCK_EX : LOCK_SH) | LOCK_NB) != 0)
        return errno == EWOULDBLOCK || errno == EAGAIN
                   ? Outcome<Directory>{{StorageCode::busy, errno}}
                   : Outcome<Directory>{io_failure()};
    return {{}, {transfer::move(core).value, transfer::move(outbox).value}};
}
Inventory inventory_opened(int dir) noexcept {
    if (dir < 0)
        return {};
    int duplicate = ::pal::native_v1::posix::open_at(dir, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (duplicate < 0)
        return {io(errno), {}};
    auto* stream = ::fdopendir(duplicate);
    if (!stream) {
        auto result = io(errno);
        (void)::close(duplicate);
        return {result, {}};
    }
    Inventory out;
    int error = 0;
    for (;;) {
        errno = 0;
        auto* item = ::readdir(stream);
        if (!item) {
            error = errno;
            break;
        }
        std::string_view name(item->d_name);
        if (name.ends_with(".json"))
            out.names.emplace_back(name);
    }
    if (::closedir(stream) != 0 && !error)
        error = errno;
    if (error)
        return {io(error), {}};
    std::sort(out.names.begin(), out.names.end());
    return out;
}
ReadReceipt read_opened(int dir, std::string name, KeyRead key) noexcept {
    if (!valid_name(name))
        return {{Code::invalid}, {}};
    if (dir < 0)
        return {{Code::missing}, {}};
    Descriptor file(::pal::native_v1::posix::open_at(
        dir, name.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    if (!file.valid())
        return errno == ENOENT ? ReadReceipt{{Code::missing}, {}} : ReadReceipt{io(errno), {}};
    auto info = fingerprint(file.get(), 0);
    if (!info.failure.ok())
        return {failure(info.failure), {}};
    if (!info.value.size)
        return {{Code::invalid}, {}};
    if (info.value.size > envelope_limit)
        return {{Code::limit}, {}};
    Bytes bytes(info.value.size);
    if (!read_all(file.get(), bytes))
        return {io(errno), {}};
    auto envelope = Json::parse(bytes, nullptr, false);
    if (!envelope.is_object() || envelope.size() != 2 || !envelope.contains("schema_version") ||
        envelope["schema_version"] != 1 || !envelope.contains("ciphertext") ||
        !envelope["ciphertext"].is_string())
        return {{Code::invalid}, {}};
    auto opened = key->open(std::exchange(*envelope["ciphertext"].get_ptr<std::string*>(), {}),
                            fern::max_wire_plaintext);
    if (auto* error = std::get_if<fern::Failure>(&opened))
        return {crypto_failure(*error), {}};
    ReadReceipt out;
    out.records.push_back({transfer::move(name), std::get<std::string>(transfer::move(opened))});
    return out;
}
Receipt synchronize_opened(OpenDirectories dirs) noexcept {
    if (::fsync(dirs.outbox) != 0 || ::fsync(dirs.core) != 0)
        return io(errno, Extent::unknown);
    return {Code::ok, Extent::committed};
}
Receipt retire_opened(OpenDirectories dirs, std::string name) noexcept {
    if (::unlinkat(dirs.outbox, name.c_str(), 0) != 0)
        return errno == ENOENT ? Receipt{Code::missing} : io(errno);
    if (::fsync(dirs.outbox) != 0)
        return io(errno, Extent::unknown);
    return {Code::ok, Extent::committed};
}
Receipt write_opened(OpenDirectories dirs, std::string name, std::string token) noexcept {
    // Token alphabet is generated by the existing Fernet implementation;
    // the old outer envelope schema remains exactly the same JSON object.
    auto payload = Json{{"schema_version", 1}, {"ciphertext", transfer::move(token)}}.dump();
    auto nonce = random_hash();
    if (!nonce.failure.ok())
        return failure(nonce.failure);
    auto temporary = "." + name + "." + hex(nonce.value) + ".tmp";
    auto dir = dirs.outbox;
    Descriptor output(::pal::native_v1::posix::open_at(
        dir, temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
    if (!output.valid())
        return io(errno);
    std::optional<Receipt> result;
    if (!write_text(output.get(), payload, 0) || ::fsync(output.get()) != 0)
        result.emplace(io(errno));
    if (auto error = output.close(); error && !result)
        result.emplace(io(error));
    if (!result && ::renameat(dir, temporary.c_str(), dir, name.c_str()) != 0)
        result.emplace(io(errno));
    if (result.has_value()) {
        if (::unlinkat(dir, temporary.c_str(), 0) != 0 && errno != ENOENT)
            result->cleanup = errno;
        return *result;
    }
    return synchronize_opened(dirs);
}
}
struct Owner::KeyState {
    std::variant<fern::Key, Receipt> loaded;
    explicit KeyState(std::variant<fern::Key, Receipt> state) noexcept
        : loaded(transfer::move(state)) {}
    Receipt status() const noexcept {
        if (auto* failure = std::get_if<Receipt>(&loaded))
            return *failure;
        return {};
    }
    KeyRead borrow() const noexcept {
        return lease::access::make_ro(std::get<fern::Key>(loaded));
    }
};
namespace {
std::variant<fern::Key, Receipt> archive_key(persistence::Key master) noexcept {
    auto derived = master.derive(prefix(purpose));
    if (!derived.failure.ok())
        return failure(derived.failure);
    Bytes bytes(derived.value.begin(), derived.value.end());
    OPENSSL_cleanse(derived.value.data(), derived.value.size());
    auto key = fern::Key::from_bytes(transfer::move(bytes));
    if (auto* error = std::get_if<fern::Failure>(&key))
        return crypto_failure(*error);
    return std::get<fern::Key>(transfer::move(key));
}
Receipt key_failure(Failure value) noexcept {
    auto receipt = failure(value);
    if (value.code == StorageCode::authentication)
        receipt.code = Code::master_key;
    else if (value.code == StorageCode::stale)
        receipt.code = Code::stale;
    receipt.extent = static_cast<Extent>(value.extent);
    return receipt;
}
}
namespace {
std::variant<fern::Key, Receipt> provided_key(std::string_view root,
                                              std::vector<unsigned char> master) noexcept {
    fern::Cleansed secret(transfer::move(master));
    if (!valid_root(root) || secret.value.size() != 32)
        return Receipt{Code::invalid};
    fern::Cleansed hash(Hash{});
    std::copy_n(secret.value.begin(), hash.value.size(), hash.value.begin());
    return archive_key(persistence::Key(hash.value));
}
std::variant<fern::Key, Receipt> stored_key(std::string root, bool write) noexcept {
    auto resolved =
        runtime_key::resolve(transfer::move(root), write ? runtime_key::Policy::create_if_pristine
                                                         : runtime_key::Policy::require_existing);
    if (!resolved.failure.ok())
        return key_failure(resolved.failure);
    if (!resolved.key)
        return Receipt{Code::master_key};
    return archive_key(*transfer::move(resolved).key);
}
}
Owner::Owner(std::string root, std::vector<unsigned char> master) noexcept
    : root_(transfer::move(root)),
      key_(std::make_unique<KeyState>(provided_key(root_, transfer::move(master)))),
      status_(key_->status()) {}
Owner::Owner(std::string root, bool write) noexcept
    : root_(transfer::move(root)), key_(std::make_unique<KeyState>(stored_key(root_, write))),
      status_(key_->status()) {}
Owner::~Owner() = default;
Inventory inventory(std::string root) noexcept {
    auto opened = directory(transfer::move(root), false, false);
    if (!opened.failure.ok())
        return {failure(opened.failure), {}};
    return inventory_opened(opened.value.outbox.get());
}
Receipt exists(NameQuery value) noexcept {
    if (!valid_name(value.name))
        return {Code::invalid};
    auto opened = directory(std::exchange(value.root, {}), false, false);
    if (!opened.failure.ok())
        return failure(opened.failure);
    if (!opened.value.outbox.valid())
        return {Code::missing};
    auto present = entry_exists(opened.value.outbox.get(), value.name.c_str());
    if (!present.failure.ok())
        return failure(present.failure);
    return {present.value ? Code::ok : Code::missing};
}
Receipt synchronize(std::string root) noexcept {
    auto opened = directory(transfer::move(root), true, false);
    if (!opened.failure.ok())
        return failure(opened.failure);
    if (!opened.value.outbox.valid())
        return {Code::missing};
    return synchronize_opened(opened.value.view());
}
Receipt retire(NameQuery value) noexcept {
    if (!valid_name(value.name))
        return {Code::invalid};
    auto opened = directory(std::exchange(value.root, {}), true, false);
    if (!opened.failure.ok())
        return failure(opened.failure);
    if (!opened.value.outbox.valid())
        return {Code::missing};
    return retire_opened(opened.value.view(), transfer::move(value).name);
}
ReadReceipt Owner::read(std::string name) const noexcept {
    if (status_.code != Code::ok)
        return {status_, {}};
    auto opened = directory(root_, false, false);
    if (!opened.failure.ok())
        return {failure(opened.failure), {}};
    return read_opened(opened.value.outbox.get(), transfer::move(name), key_->borrow());
}
ReadReceipt Owner::read_all() const noexcept {
    if (status_.code != Code::ok)
        return {status_, {}};
    auto opened = directory(root_, false, false);
    if (!opened.failure.ok())
        return {failure(opened.failure), {}};
    auto names = inventory_opened(opened.value.outbox.get());
    if (names.receipt.code != Code::ok)
        return {names.receipt, {}};
    if (!std::ranges::all_of(names.names, valid_name))
        return {{Code::invalid}, {}};
    ReadReceipt out;
    out.records.reserve(names.names.size());
    for (auto name : transfer::Drain{transfer::move(names).names}) {
        auto read = read_opened(opened.value.outbox.get(), transfer::move(name), key_->borrow());
        if (read.receipt.code != Code::ok) {
            for (auto record = out.records.begin(); record != out.records.end(); ++record)
                OPENSSL_cleanse(record->plaintext.data(), record->plaintext.size());
            return {read.receipt, {}};
        }
        out.records.push_back(std::exchange(read.records.front(), {}));
    }
    return out;
}
Receipt Owner::write(Write value) const noexcept {
    fern::Cleansed plaintext(std::exchange(value.plaintext, {}));
    if (status_.code != Code::ok)
        return status_;
    if (plaintext.value.empty())
        return {Code::invalid};
    auto digest = sha256_text(value.operation);
    if (!digest.failure.ok())
        return failure(digest.failure);
    auto sealed = key_->borrow()->seal(std::exchange(plaintext.value, {}), value.timestamp,
                                       fern::max_wire_plaintext);
    if (auto* error = std::get_if<fern::Failure>(&sealed))
        return crypto_failure(*error);
    auto opened = directory(root_, true, true);
    if (!opened.failure.ok())
        return failure(opened.failure);
    return write_opened(opened.value.view(), hex(digest.value) + ".json",
                        std::get<std::string>(transfer::move(sealed)));
}

namespace {
// Read only the top-level owner fields of an authenticated canonical JSON
// record. Unrelated raw values (including arbitrary precision numbers)
// remain byte-for-byte opaque: this is not a second full JSON parser.
struct Span {
    std::size_t first{}, last{};
};
struct RowSpan {
    Span body;
    Span identity;
    Span source;
    std::optional<Span> timestamp;
};
struct MemberSpan {
    Span name, value;
};
struct TaskFields {
    std::optional<Span> operation, state, version, range_version, plan, timezone, source, kind,
        target;
    std::optional<std::vector<RowSpan>> records;
    std::vector<MemberSpan> authored;
    std::size_t end{};
};
std::optional<RowSpan> scan_row(archive_json::Cursor scan) noexcept {
    auto value = scan.value;
    auto begin = scan.offset;
    if (scan.offset == value.size() || value[scan.offset++] != '{')
        return {};
    std::optional<Span> identity, source, type, timestamp;
    scan.space();
    for (;;) {
        auto key = scan.offset;
        if (!scan.string_end())
            return {};
        auto name = value.substr(key, scan.offset - key);
        scan.space();
        if (scan.offset == value.size() || value[scan.offset++] != ':')
            return {};
        scan.space();
        auto first = scan.offset;
        if (!scan.value_end())
            return {};
        auto field = [value, first, limit = scan.offset](std::optional<Span>* dst) {
            if (*dst || value[first] != '"')
                return false;
            dst->emplace(Span{first, limit});
            return true;
        };
        if (name == "\"message_id\"" && !field(&identity))
            return {};
        if (name == "\"conversation_id\"" && !field(&source))
            return {};
        if (name == "\"type\"" && !field(&type))
            return {};
        if (name == "\"timestamp\"") {
            if (timestamp)
                return {};
            timestamp.emplace(Span{first, scan.offset});
        }
        scan.space();
        if (scan.offset == value.size())
            return {};
        if (value[scan.offset] == '}') {
            ++scan.offset;
            break;
        }
        if (value[scan.offset++] != ',')
            return {};
        scan.space();
    }
    if (!identity || !source || !type ||
        value.substr(type->first, type->last - type->first) != "\"message\"")
        return {};
    return RowSpan{{begin, scan.offset}, *identity, *source, timestamp};
}
std::optional<TaskFields> task_fields(std::string_view value, bool collect_rows,
                                      bool collect_authored) noexcept {
    if (!valid_utf8(value))
        return {};
    archive_json::Cursor cursor{value};
    TaskFields result;
    cursor.space();
    if (cursor.offset == value.size() || value[cursor.offset++] != '{')
        return {};
    cursor.space();
    if (cursor.offset == value.size() || value[cursor.offset] == '}')
        return {};
    for (;;) {
        auto key = cursor.offset;
        if (!cursor.string_end())
            return {};
        auto name = value.substr(key, cursor.offset - key);
        auto key_end = cursor.offset;
        cursor.space();
        if (cursor.offset == value.size() || value[cursor.offset++] != ':')
            return {};
        cursor.space();
        auto first = cursor.offset;
        if (collect_rows && name == "\"records\"") {
            if (result.records || cursor.offset == value.size() || value[cursor.offset++] != '[')
                return {};
            result.records.emplace();
            cursor.space();
            if (cursor.offset == value.size())
                return {};
            if (value[cursor.offset] == ']')
                ++cursor.offset;
            else
                for (;;) {
                    auto row = scan_row(cursor);
                    if (!row)
                        return {};
                    cursor.offset = row->body.last;
                    result.records->push_back(*row);
                    cursor.space();
                    if (cursor.offset == value.size())
                        return {};
                    if (value[cursor.offset] == ']') {
                        ++cursor.offset;
                        break;
                    }
                    if (value[cursor.offset++] != ',')
                        return {};
                    cursor.space();
                }
        } else if (!cursor.value_end())
            return {};
        Span span{first, cursor.offset};
        if (collect_authored && name != "\"state\"" && name != "\"range_version\"" &&
            name != "\"range_task_version\"" && name != "\"range_plan\"")
            result.authored.push_back({{key, key_end}, span});
        auto set = [span](std::optional<Span>* dest) {
            if (*dest)
                return false;
            dest->emplace(span);
            return true;
        };
        if (name == "\"operation_id\"" && !set(&result.operation))
            return {};
        if (name == "\"state\"" && !set(&result.state))
            return {};
        if (name == "\"range_task_version\"" && !set(&result.version))
            return {};
        if (name == "\"range_version\"" && !set(&result.range_version))
            return {};
        if (name == "\"range_plan\"" && !set(&result.plan))
            return {};
        if (name == "\"timezone\"" && !set(&result.timezone))
            return {};
        if (name == "\"source_incarnation\"" && !set(&result.source))
            return {};
        if (name == "\"kind\"" && !set(&result.kind))
            return {};
        if (name == "\"target_incarnation\"" && !set(&result.target))
            return {};
        cursor.space();
        if (cursor.offset == value.size())
            return {};
        if (value[cursor.offset] == ',') {
            ++cursor.offset;
            cursor.space();
            continue;
        }
        if (value[cursor.offset] != '}')
            return {};
        result.end = cursor.offset++;
        cursor.space();
        if (cursor.offset != value.size())
            return {};
        if (collect_authored) {
            auto key = [value](MemberSpan member) {
                return value.substr(member.name.first, member.name.last - member.name.first);
            };
            std::ranges::sort(result.authored, {}, key);
            for (std::size_t n = 1; n < result.authored.size(); ++n)
                if (key(result.authored[n - 1]) == key(result.authored[n]))
                    return {};
        }
        return result;
    }
}
std::string_view field_view(std::string_view raw, Span span) noexcept {
    return raw.substr(span.first, span.last - span.first);
}
std::optional<std::string> text_field(std::string_view raw, std::optional<Span> span) noexcept {
    if (!span || raw[span->first] != '"')
        return {};
    auto value = Json::parse(field_view(raw, *span), nullptr, false);
    if (!value.is_string())
        return {};
    return std::exchange(*value.get_ptr<std::string*>(), {});
}
std::optional<std::string> digest_record(std::string_view raw) noexcept {
    auto hashed = sha256_text(raw);
    if (!hashed.failure.ok())
        return {};
    return hex(hashed.value);
}
// Compare canonical authored fields without reserializing dialogue or
// comparing ledger-owned publication state. Both codecs sort object keys.
bool same_authored(std::string_view left, std::span<const MemberSpan> left_fields,
                   std::string_view right, std::span<const MemberSpan> right_fields) noexcept {
    if (left_fields.size() != right_fields.size())
        return false;
    for (std::size_t i = 0; i < left_fields.size(); ++i) {
        if (field_view(left, left_fields[i].name) != field_view(right, right_fields[i].name) ||
            field_view(left, left_fields[i].value) != field_view(right, right_fields[i].value))
            return false;
    }
    return true;
}
std::variant<bool, Receipt> layout_ready(int core) noexcept {
    Descriptor marker(::pal::native_v1::posix::open_at(
        core, "history-layout.json", O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    if (!marker.valid()) {
        if (errno == ENOENT)
            return false;
        return io(errno);
    }
    auto info = fingerprint(marker.get(), 0);
    if (!info.failure.ok())
        return failure(info.failure);
    if (!info.value.size)
        return Receipt{Code::invalid};
    // The layout marker is a small generated owner record, not a document.
    if (info.value.size > 1024 * 1024)
        return Receipt{Code::limit};
    Bytes bytes(info.value.size);
    if (!read_all(marker.get(), bytes))
        return io(errno);
    auto parsed = Json::parse(bytes, nullptr, false);
    if (parsed.is_discarded())
        return Receipt{Code::invalid};
    return parsed.is_object() && parsed.contains("schema_version") &&
           parsed["schema_version"] == 1 && parsed.contains("phase") && parsed["phase"] == "done";
}
// Fresh-layout creation is a cold archive owner effect. Keep the same
// core-directory fence used by the journal, and never reinterpret a
// legacy archive, an unfinished migration or an existing layout marker.
Receipt ensure_current_layout(std::string const root) noexcept {
    auto core = persistence::directory(root, true);
    if (!core.failure.ok())
        return failure(core.failure);
    if (!core.value.valid())
        return {Code::invalid};
    auto ready = layout_ready(core.value.get());
    if (auto* error = std::get_if<Receipt>(&ready))
        return *error;
    if (std::get<bool>(ready))
        return ::fsync(core.value.get()) == 0 ? Receipt{} : io(errno, Extent::unknown);
    for (auto name : {"history-layout.json", "history-archive-cursors"}) {
        auto found = entry_exists(core.value.get(), name);
        if (!found.failure.ok())
            return failure(found.failure);
        if (found.value)
            return {Code::invalid};
    }
    Descriptor data(::pal::native_v1::posix::open_at(
        core.value.get(), "..", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (!data.valid())
        return io(errno);
    for (auto name : {"conversation-history", "history-backups"}) {
        auto found = entry_exists(data.get(), name);
        if (!found.failure.ok())
            return failure(found.failure);
        if (found.value)
            return {Code::invalid};
    }
    auto scan = [](int dir, bool all) -> Receipt {
        int copy = ::pal::native_v1::posix::open_at(dir, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (copy < 0)
            return io(errno);
        auto* stream = ::fdopendir(copy);
        if (!stream) {
            auto result = io(errno);
            ::close(copy);
            return result;
        }
        Receipt result;
        for (;;) {
            errno = 0;
            auto* entry = ::readdir(stream);
            if (!entry) {
                if (errno) {
                    result.code = Code::io;
                    result.system = errno;
                }
                break;
            }
            std::string_view name(entry->d_name);
            if (name == "." || name == "..")
                continue;
            if (all || name.starts_with(".history-migration-") ||
                name.starts_with(".history-layout.")) {
                result.code = Code::invalid;
                break;
            }
        }
        if (::closedir(stream) != 0 && result.code == Code::ok)
            return io(errno);
        return result;
    };
    auto clean = scan(data.get(), false);
    if (clean.code != Code::ok)
        return clean;
    if (auto checked = scan(core.value.get(), false); checked.code != Code::ok)
        return checked;
    auto outbox = open_child(core.value.get(), "history-outbox", false);
    if (!outbox.failure.ok())
        return failure(outbox.failure);
    if (outbox.value.valid()) {
        if (::flock(outbox.value.get(), LOCK_SH | LOCK_NB) != 0)
            return errno == EWOULDBLOCK || errno == EAGAIN
                       ? Receipt{Code::busy, Extent::not_applied, errno}
                       : io(errno);
        auto empty = scan(outbox.value.get(), true);
        if (empty.code != Code::ok)
            return empty;
    }
    // Atomic no-replace publication; a competing marker author never loses
    // its state. The tiny current-layout marker has the existing schema.
    constexpr std::string_view marker = R"({"schema_version":1,"phase":"done"})";
    auto nonce = random_hash();
    if (!nonce.failure.ok())
        return failure(nonce.failure);
    auto temporary = ".history-layout." + hex(nonce.value) + ".tmp";
    auto dir = core.value.get();
    Descriptor output(::pal::native_v1::posix::open_at(
        dir, temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
    if (!output.valid())
        return io(errno);
    std::optional<Receipt> result;
    if (!write_text(output.get(), marker, 0) || ::fsync(output.get()) != 0)
        result.emplace(io(errno));
    if (auto error = output.close(); error && !result)
        result.emplace(io(error));
    bool linked = false;
    if (!result) {
        if (::linkat(dir, temporary.c_str(), dir, "history-layout.json", 0) != 0)
            result.emplace(errno == EEXIST ? Receipt{Code::stale} : io(errno));
        else
            linked = true;
    }
    if (::unlinkat(dir, temporary.c_str(), 0) != 0) {
        if (!result)
            result.emplace(io(errno, linked ? Extent::unknown : Extent::not_applied));
        else
            result->cleanup = errno;
    }
    if (linked && ::fsync(dir) != 0 && !result)
        result.emplace(io(errno, Extent::unknown));
    return result.value_or(Receipt{});
}
// Map the persisted owner state onto the generated Jacquard relation.
using AdmissionPhase = jacquard::ArchiveAdmissionPhase;
constexpr bool authorizing_edge(archive::State state) noexcept {
    auto from = state == archive::State::prepared ? AdmissionPhase::State::Prepared
                                                  : AdmissionPhase::State::Committed;
    for (auto edge : AdmissionPhase::Tab::kEdges)
        if (edge.from == from && edge.event == AdmissionPhase::Event::Authorize)
            return edge.to == AdmissionPhase::State::Committed;
    return false;
}
static_assert(authorizing_edge(archive::State::prepared));
static_assert(!authorizing_edge(archive::State::committed));
struct AdmittedRecord {
    archive::Batch batch;
    Pending pending;
    Span state;
    std::optional<Span> target;
    std::size_t end{};
    std::vector<MemberSpan> authored;
};
std::variant<AdmittedRecord, Receipt> admit_record(std::string name, std::string_view raw,
                                                   std::optional<std::string> digest,
                                                   bool collect_authored) noexcept {
    auto fields = task_fields(raw, true, collect_authored);
    if (!fields || !fields->records || !fields->state)
        return Receipt{Code::invalid};
    archive::AdmissionQuery admission{name,
                                      text_field(raw, fields->kind),
                                      text_field(raw, fields->state),
                                      text_field(raw, fields->operation),
                                      text_field(raw, fields->source),
                                      text_field(raw, fields->target),
                                      text_field(raw, fields->timezone),
                                      {}};
    if (!admission.timezone)
        return Receipt{Code::invalid};
    Mode mode = Mode::legacy;
    if (fields->range_version) {
        if (field_view(raw, *fields->range_version) != "1")
            return Receipt{Code::invalid};
        mode = Mode::ranges;
    }
    if (fields->version) {
        if (mode != Mode::ranges || field_view(raw, *fields->version) != "1")
            return Receipt{Code::invalid};
        mode = Mode::calendar;
    }
    if (fields->plan &&
        (mode == Mode::legacy || admission.state != std::optional<std::string>("committed")))
        return Receipt{Code::invalid};
    auto fingerprint = digest ? transfer::move(digest) : digest_record(raw);
    if (!fingerprint)
        return Receipt{Code::unavailable};
    Pending pending;
    pending.name.assign(transfer::move(name));
    pending.timezone.assign(*admission.timezone);
    pending.digest.assign(*transfer::move(fingerprint));
    pending.mode = mode;
    pending.planned = fields->plan.has_value();
    admission.rows.emplace();
    admission.rows->reserve(fields->records->size());
    for (auto row : *fields->records) {
        admission.rows->push_back(
            {"message", text_field(raw, row.identity), text_field(raw, row.source)});
    }
    auto checked = archive::admit(transfer::move(admission));
    if (checked.code == archive::AdmissionCode::hash_unavailable)
        return Receipt{Code::unavailable};
    if (checked.code != archive::AdmissionCode::ok || !checked.batch)
        return Receipt{Code::invalid};
    pending.operation.assign(checked.batch->operation_id);
    pending.state = checked.batch->state;
    return AdmittedRecord{*transfer::move(checked).batch,
                          transfer::move(pending),
                          *fields->state,
                          fields->target,
                          fields->end,
                          std::exchange(fields->authored, {})};
}
struct InventoryGuard {
    std::vector<Record> records;
    ~InventoryGuard() {
        for (auto record = records.begin(); record != records.end(); ++record)
            OPENSSL_cleanse(record->plaintext.data(), record->plaintext.size());
    }
};
// The original v1 writer sorted object keys. The ordered-JSON writer
// emitted declaration order for both plan and header. Rejoin those exact
// bytes only for that persisted layout. The entire plan and every digest
// must still match before publication.
enum class DailyEncoding { canonical, native_order };
std::string daily_json(Json value, DailyEncoding encoding) noexcept {
    if (encoding == DailyEncoding::native_order)
        return value.dump();
    return nlohmann::json(value).dump();
}
std::optional<std::string> plan_json(std::string recorded_at,
                                     std::span<const archive_range::Proof> proofs,
                                     DailyEncoding encoding) noexcept {
    if (recorded_at.empty() || !valid_utf8(recorded_at))
        return {};
    auto ranges = Json::array();
    for (auto part = proofs.begin(); part != proofs.end(); ++part) {
        if (!valid_utf8(part->day) || !valid_utf8(part->digest) || !valid_utf8(part->base.anchor))
            return {};
        auto stamp = [](std::optional<archive_range::Stamp> bound) -> Json {
            if (!bound)
                return nullptr;
            auto s = *bound;
            return Json::array(
                {s.device, s.inode, s.size, s.mseconds, s.mnano, s.cseconds, s.cnano});
        }(part->base.stamp);
        ranges.push_back(
            {{"day", part->day},
             {"base", Json::array({transfer::move(stamp), part->base.anchor, part->base.complete})},
             {"size", part->size},
             {"digest", part->digest}});
    }
    return daily_json(
        Json{{"recorded_at", transfer::move(recorded_at)}, {"ranges", transfer::move(ranges)}},
        encoding);
}
struct DailySource {
    std::string timezone;
    std::vector<DailyPartition> partitions;
    std::optional<std::vector<std::string>> row_days;
};
std::optional<archive_range::Boundary> decode_plan_base(Json const* raw) noexcept {
    if (!raw->is_array() || raw->size() != 3 || !(*raw)[1].is_string() || !(*raw)[2].is_boolean())
        return {};
    archive_range::Boundary base{{}, (*raw)[1].get<std::string>(), (*raw)[2].get<bool>()};
    auto const* stamp = &(*raw)[0];
    if (stamp->is_null())
        return base;
    if (!stamp->is_array() || stamp->size() != 7)
        return {};
    // This schema is written only by C++ (canonical integer fields).
    for (std::size_t i = 0; i < 3; ++i)
        if (!(*stamp)[i].is_number_unsigned())
            return {};
    for (std::size_t i = 3; i < 7; ++i)
        if (!(*stamp)[i].is_number_integer() ||
            ((*stamp)[i].is_number_unsigned() &&
             (*stamp)[i].get<std::uint64_t>() >
                 static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())))
            return {};
    auto mn = (*stamp)[4].get<std::int64_t>(), cn = (*stamp)[6].get<std::int64_t>();
    if (mn < 0 || mn >= 1000000000 || cn < 0 || cn >= 1000000000)
        return {};
    base.stamp.emplace(
        archive_range::Stamp{(*stamp)[0].get<std::uint64_t>(), (*stamp)[1].get<std::uint64_t>(),
                             (*stamp)[2].get<std::uint64_t>(), (*stamp)[3].get<std::int64_t>(), mn,
                             (*stamp)[5].get<std::int64_t>(), cn});
    return base;
}
// The authenticated object contains the exact canonical rows. Group
// their local spans once; no JSON DOM or caller-supplied row body.
bool group_rows(DailySource* source, std::string_view raw, std::span<const RowSpan> spans,
                std::string_view incarnation) noexcept {
    if (!source->row_days || spans.size() != source->row_days->size() ||
        !Json::parse(incarnation, nullptr, false).is_string())
        return false;
    if (source->partitions.empty())
        return spans.empty();
    for (std::size_t i = 1; i < source->partitions.size(); ++i)
        if (source->partitions[i - 1].day >= source->partitions[i].day)
            return false;
    std::set<std::string> identities;
    std::vector<std::size_t> sizes(source->partitions.size()), indices;
    indices.reserve(spans.size());
    for (std::size_t i = 0; i < spans.size(); ++i) {
        auto const* day = &(*source->row_days)[i];
        auto part = std::ranges::lower_bound(source->partitions, *day, {}, &DailyPartition::day);
        if (part == source->partitions.end() || part->day != *day)
            return false;
        auto index = static_cast<std::size_t>(part - source->partitions.begin());
        auto entry = spans[i];
        auto field = [raw](Span span) { return raw.substr(span.first, span.last - span.first); };
        auto identity = Json::parse(field(entry.identity), nullptr, false);
        if (field(entry.source) != incarnation || !identity.is_string() ||
            !identities.insert(std::exchange(*identity.get_ptr<std::string*>(), {})).second)
            return false;
        auto row = field(entry.body);
        // Canonical JSONL records cannot contain a raw line break. String
        // contents containing escaped CR/LF are opaque and remain untouched.
        if (row.find_first_of("\r\n") != std::string_view::npos ||
            row.size() >= std::numeric_limits<std::size_t>::max() - sizes[index])
            return false;
        sizes[index] += row.size() + 1;
        indices.push_back(index);
    }
    for (std::size_t i = 0; i < sizes.size(); ++i) {
        if (!sizes[i])
            return false;
        source->partitions[i].rows.reserve(sizes[i]);
    }
    for (std::size_t i = 0; i < spans.size(); ++i) {
        auto span = spans[i].body;
        auto* rows = &source->partitions[indices[i]].rows;
        rows->append(raw.substr(span.first, span.last - span.first));
        rows->push_back('\n');
    }
    return true;
}
// Rebuild range bytes from the original canonical rows. A retry consumes
// the persisted plan, never a new date boundary or wall-clock value.
bool resolve_daily(Task* task, DailySource source, std::optional<std::string_view> prior,
                   DailyEncoding encoding) noexcept {
    if (source.timezone.empty() || !valid_utf8(source.timezone))
        return false;
    auto saved = prior ? Json::parse(*prior, nullptr, false) : Json{};
    if (prior) {
        if (!saved.is_object() || saved.size() != 2 || !saved.contains("recorded_at") ||
            !saved["recorded_at"].is_string() || !saved.contains("ranges") ||
            !saved["ranges"].is_array() || saved["ranges"].size() != source.partitions.size())
            return false;
        task->recorded_at.assign(saved["recorded_at"].get<std::string>());
    }
    if (task->recorded_at.empty() || !valid_utf8(task->recorded_at))
        return false;
    task->partitions.reserve(source.partitions.size());
    for (std::size_t i = 0; i < source.partitions.size(); ++i) {
        auto part = std::exchange(source.partitions[i], {});
        if (!valid_utf8(part.day) || part.rows.empty() || part.rows.back() != '\n')
            return false;
        if (prior) {
            if (part.fresh_base)
                return false;
            auto const* entry = &saved["ranges"][i];
            if (!entry->is_object() || entry->size() != 4 || !entry->contains("day") ||
                (*entry)["day"] != part.day || !entry->contains("base"))
                return false;
            auto decoded = decode_plan_base(&(*entry)["base"]);
            if (!decoded)
                return false;
            part.fresh_base.emplace(*transfer::move(decoded));
        }
        if (!part.fresh_base || !part.fresh_base->complete)
            return false;
        auto base = std::exchange(*part.fresh_base, {});
        if (!base.stamp || !base.stamp->size) {
            auto header = daily_json(Json{{"type", "header"},
                                          {"schema_version", 2},
                                          {"kind", "daily_dialogue"},
                                          {"date", part.day},
                                          {"timezone", source.timezone},
                                          {"recorded_at", task->recorded_at},
                                          {"redaction", "recognizable_credentials"}},
                                     encoding);
            header += '\n';
            part.rows.insert(0, header);
        }
        task->partitions.push_back(
            {std::exchange(part.day, {}), transfer::move(base), {}, transfer::move(part).rows});
    }
    return true;
}
namespace ff = flux_foundry;

struct TaskInput {
    std::string root;
    KeyRead key;
    Task task;
    std::optional<DailySource> daily;
    std::optional<std::string> expected_digest;
};
struct TaskBound {
    Directory dirs;
    std::string name;
    std::optional<std::string> token;
    archive_range::ValidatedBatch batch;
    std::vector<archive_range::Proof> proofs;
};
struct TaskPrepared {
    Directory dirs;
    std::string name;
    archive_range::ValidatedBatch batch;
    Receipt plan;
};
struct TaskPublished {
    Directory dirs;
    std::string name;
    TaskReceipt receipt;
};
template <class T> using FlowResult = ff::result_t<T, TaskReceipt>;
template <class T> FlowResult<T> task_error(TaskStage stage, Receipt receipt) noexcept {
    return FlowResult<T>{ff::error_tag, TaskReceipt{stage, receipt, {}}};
}
std::variant<TaskBound, TaskReceipt> bind_task(TaskInput value) noexcept {
    auto refuse = [](TaskStage stage, Receipt receipt) { return TaskReceipt{stage, receipt, {}}; };
    fern::Cleansed expected(std::exchange(value.task.expected, {}));
    auto digest = sha256_text(value.task.operation);
    if (!digest.failure.ok())
        return refuse(TaskStage::admission, failure(digest.failure));
    auto name = hex(digest.value) + ".json";
    auto dirs = directory(value.root, true, false);
    if (!dirs.failure.ok())
        return refuse(TaskStage::admission, failure(dirs.failure));
    auto existing = read_opened(dirs.value.outbox.get(), name, value.key);
    if (existing.receipt.code != Code::ok)
        return refuse(TaskStage::admission, existing.receipt);
    fern::Cleansed raw(std::exchange(existing.records.front().plaintext, {}));
    if (value.expected_digest) {
        auto actual = digest_record(raw.value);
        if (!actual)
            return refuse(TaskStage::admission, {Code::unavailable});
        if (*actual != *value.expected_digest)
            return refuse(TaskStage::admission, {Code::stale});
    } else if (raw.value != expected.value)
        return refuse(TaskStage::admission, {Code::stale});
    bool calendar = value.daily && value.daily->row_days.has_value();
    auto fields = task_fields(raw.value, calendar, false);
    if (!fields || !fields->operation || !fields->state || !fields->version ||
        !fields->range_version)
        return refuse(TaskStage::admission, {Code::invalid});
    auto field = [view = std::string_view(raw.value)](Span span) {
        return view.substr(span.first, span.last - span.first);
    };
    auto operation = Json::parse(field(*fields->operation), nullptr, false);
    auto state = field(*fields->state);
    // The checkpoint/admission owner has already committed this batch.
    if (!operation.is_string() || operation != value.task.operation ||
        field(*fields->version) != "1" || field(*fields->range_version) != "1" ||
        state != "\"committed\"")
        return refuse(TaskStage::admission, {Code::invalid});
    const auto prior = fields->plan ? std::optional(field(*fields->plan)) : std::nullopt;
    const auto encoding = prior && prior->starts_with("{\"recorded_at\":")
                              ? DailyEncoding::native_order
                              : DailyEncoding::canonical;
    if (value.daily) {
        if (!fields->timezone)
            return refuse(TaskStage::admission, {Code::invalid});
        if (calendar) {
            if (!fields->records || !fields->source)
                return refuse(TaskStage::admission, {Code::invalid});
            auto zone = text_field(raw.value, fields->timezone);
            if (!zone)
                return refuse(TaskStage::calendar, {Code::invalid_timezone});
            archive_calendar::Query query{*transfer::move(zone), {}};
            query.timestamps.reserve(fields->records->size());
            for (std::size_t i = 0; i < fields->records->size(); ++i)
                query.timestamps.push_back(text_field(raw.value, (*fields->records)[i].timestamp));
            value.daily->timezone.assign(query.timezone);
            auto dates = archive_calendar::resolve(transfer::move(query));
            if (dates.code != archive_calendar::Code::ok)
                return refuse(TaskStage::calendar,
                              {dates.code == archive_calendar::Code::invalid_zone
                                   ? Code::invalid_timezone
                                   : Code::calendar_range});
            value.daily->row_days.emplace(transfer::move(dates).days);
            {
                std::set<std::string_view> unique;
                for (auto day = (*value.daily->row_days).cbegin();
                     day != (*value.daily->row_days).cend(); ++day)
                    unique.insert(*day);
                value.daily->partitions.reserve(unique.size());
                for (auto day : unique)
                    value.daily->partitions.push_back({std::string(day), {}, {}});
            }
            if (!group_rows(&*value.daily, raw.value, *fields->records, field(*fields->source)))
                return refuse(TaskStage::admission, {Code::invalid});
        } else if (Json::parse(field(*fields->timezone), nullptr, false) != value.daily->timezone)
            return refuse(TaskStage::admission, {Code::invalid});
        if (calendar) {
            auto layout = layout_ready(dirs.value.core.get());
            if (auto* error = std::get_if<Receipt>(&layout))
                return refuse(TaskStage::admission, *error);
            if (!std::get<bool>(layout))
                return refuse(TaskStage::admission, {Code::invalid});
            // An existing plan owns its predecessor bounds. Only a fresh plan may
            // probe/adopt the current day; the native cursor handles the warm path.
            if (!fields->plan) {
                for (std::size_t i = 0; i < value.daily->partitions.size(); ++i) {
                    auto* part = &value.daily->partitions[i];
                    auto base = archive_range::prepare_boundary({value.root, part->day});
                    if (base.code != archive_range::Code::ok)
                        return TaskReceipt{
                            TaskStage::boundary,
                            {},
                            {archive_range::BatchStage::boundary, i, transfer::move(base), {}, 0}};
                    part->fresh_base.emplace(transfer::move(base).boundary);
                }
            }
        }
        if (!resolve_daily(&value.task, std::exchange(*value.daily, {}), prior, encoding))
            return refuse(TaskStage::admission, {Code::invalid});
    }
    auto batch = archive_range::PublishBatch{std::exchange(value.root, {}),
                                             std::exchange(value.task.partitions, {})};
    auto validated = value.daily ? archive_range::author_batch(transfer::move(batch))
                                 : archive_range::validate_batch(transfer::move(batch));
    if (std::holds_alternative<archive_range::BatchReceipt>(validated))
        return TaskReceipt{TaskStage::validation,
                           {Code::invalid},
                           std::get<archive_range::BatchReceipt>(transfer::move(validated))};
    auto proofs = std::get<archive_range::ValidatedBatch>(validated).proofs();
    auto plan = plan_json(std::exchange(value.task.recorded_at, {}), proofs, encoding);
    if (!plan)
        return refuse(TaskStage::admission, {Code::invalid});
    std::optional<std::string> token;
    if (fields->plan) {
        if (field(*fields->plan) != *plan)
            return refuse(TaskStage::admission, {Code::invalid});
    } else {
        // Append only the typed plan. The original committed record body,
        // including its numeric and string spelling, remains opaque.
        raw.value.insert(fields->end, ",\"range_plan\":" + *plan);
        auto sealed = value.key->seal(std::exchange(raw.value, {}), value.task.timestamp,
                                      fern::max_wire_plaintext);
        if (auto* error = std::get_if<fern::Failure>(&sealed))
            return refuse(TaskStage::persist, crypto_failure(*error));
        token.emplace(std::get<std::string>(transfer::move(sealed)));
    }
    return TaskBound{transfer::move(dirs).value, transfer::move(name), transfer::move(token),
                     std::get<archive_range::ValidatedBatch>(transfer::move(validated)),
                     transfer::move(proofs)};
}
FlowResult<TaskPrepared> persist_task(FlowResult<TaskBound> input) noexcept {
    auto value = transfer::move(input).value();
    auto receipt =
        value.token ? write_opened(value.dirs.view(), value.name, std::exchange(*value.token, {}))
                    : synchronize_opened(value.dirs.view());
    if (receipt.code != Code::ok || receipt.extent != Extent::committed)
        return task_error<TaskPrepared>(TaskStage::persist, receipt);
    return FlowResult<TaskPrepared>{ff::value_tag,
                                    TaskPrepared{{value.dirs.core.take(), value.dirs.outbox.take()},
                                                 std::exchange(value.name, {}),
                                                 transfer::move(value).batch,
                                                 receipt}};
}
FlowResult<TaskPublished> publish_task(FlowResult<TaskPrepared> input) noexcept {
    auto value = transfer::move(input).value();
    auto count = value.batch.size();
    TaskPublished publication{
        {value.dirs.core.take(), value.dirs.outbox.take()},
        std::exchange(value.name, {}),
        TaskReceipt{TaskStage::publish, value.plan,
                    archive_range::publish_validated(transfer::move(value).batch)}};
    if (publication.receipt.ranges.stage != archive_range::BatchStage::complete ||
        publication.receipt.ranges.joined.size() != count)
        return FlowResult<TaskPublished>{ff::error_tag, transfer::move(publication).receipt};
    return FlowResult<TaskPublished>{ff::value_tag, transfer::move(publication)};
}
FlowResult<TaskReceipt> retire_task(FlowResult<TaskPublished> input) noexcept {
    auto value = transfer::move(input).value();
    auto retired = retire_opened(value.dirs.view(), std::exchange(value.name, {}));
    if (retired.code != Code::ok || retired.extent != Extent::committed)
        return FlowResult<TaskReceipt>{
            ff::error_tag,
            TaskReceipt{TaskStage::retire, retired, transfer::move(value).receipt.ranges}};
    return FlowResult<TaskReceipt>{
        ff::value_tag,
        TaskReceipt{TaskStage::complete, retired, transfer::move(value).receipt.ranges}};
}
inline constexpr auto task_flow = ff::make_blueprint<TaskBound, TaskReceipt>() |
                                  ff::then(&persist_task) | ff::then(&publish_task) |
                                  ff::then(&retire_task) | ff::end();
struct Receiver {
    using value_type = FlowResult<TaskReceipt>;
    // The pinned fast runner copies receivers. This pointer borrows only
    // the lexical output Lease; the all-synchronous pipeline never escapes.
    lease::access::exclusive_access<TaskReceipt>* output;
    void emplace(value_type value) noexcept {
        if (value.has_value())
            output->assign(transfer::move(value).value());
        else
            output->assign(transfer::move(value).error());
    }
};
}
namespace {
DailyReceipt run_task(TaskInput input) noexcept {
    auto bound = bind_task(transfer::move(input));
    if (std::holds_alternative<TaskReceipt>(bound))
        return {std::get<TaskReceipt>(transfer::move(bound)), {}};
    auto value = std::get<TaskBound>(transfer::move(bound));
    auto proofs = std::exchange(value.proofs, {});
    TaskReceipt output{TaskStage::admission, {Code::unavailable}, {}};
    {
        auto access = lease::access::make_rw(output);
        auto runner = ff::make_fast_runner_view(task_flow, Receiver{&access});
        runner(transfer::move(value));
    }
    return {transfer::move(output), transfer::move(proofs)};
}
}
TaskReceipt Owner::complete(Task value) const noexcept {
    if (status_.code != Code::ok)
        return {TaskStage::admission, status_, {}};
    return run_task({root_, key_->borrow(), transfer::move(value), {}, {}}).receipt;
}
DailyReceipt Owner::complete_daily(DailyTask value) const noexcept {
    if (status_.code != Code::ok)
        return {{TaskStage::admission, status_, {}}, {}};
    Task task{std::exchange(value.operation, {}),
              std::exchange(value.expected, {}),
              std::exchange(value.recorded_at, {}),
              value.timestamp,
              {}};
    return run_task(
        {root_,
         key_->borrow(),
         transfer::move(task),
         DailySource{std::exchange(value.timezone, {}), std::exchange(value.partitions, {}), {}},
         {}});
}
DailyReceipt Owner::complete_calendar(CalendarTask value) const noexcept {
    if (status_.code != Code::ok)
        return {{TaskStage::admission, status_, {}}, {}};
    auto now = archive_calendar::now();
    if (!now)
        return {{TaskStage::calendar, {Code::unavailable}, {}}, {}};
    Task task{std::exchange(value.operation, {}),
              {},
              std::exchange(now->recorded_at, {}),
              now->epoch_seconds,
              {}};
    DailySource source{{}, {}, std::vector<std::string>{}};
    return run_task({root_, key_->borrow(), transfer::move(task), transfer::move(source),
                     transfer::move(value).expected_digest});
}

PlanReceipt Owner::classify(Checkpoint value) const noexcept {
    auto read = read_all();
    if (read.receipt.code != Code::ok)
        return {read.receipt, {}};
    InventoryGuard inventory{transfer::move(read).records};
    archive::Query query{std::exchange(value.incarnation, {}),
                         std::exchange(value.live, {}),
                         std::exchange(value.compact_ids, {}),
                         {}};
    std::vector<Pending> entries;
    query.batches.reserve(inventory.records.size());
    entries.reserve(inventory.records.size());
    std::optional<std::size_t> planned;
    for (auto record = inventory.records.begin(); record != inventory.records.end(); ++record) {
        auto checked = admit_record(record->name, record->plaintext, {}, false);
        if (auto* error = std::get_if<Receipt>(&checked))
            return {*error, {}};
        auto admitted = std::get<AdmittedRecord>(transfer::move(checked));
        if (admitted.pending.planned) {
            if (planned)
                return {{Code::invalid}, {}};
            planned.emplace(entries.size());
        }
        query.batches.push_back(std::exchange(admitted.batch, {}));
        entries.push_back(transfer::move(admitted).pending);
    }
    auto decisions = archive::plan(transfer::move(query));
    if (decisions.code != archive::Code::ok || decisions.decisions.size() != entries.size())
        return {{Code::invalid}, {}};
    if (planned) {
        auto it = std::ranges::find(decisions.decisions, *planned, &archive::Decision::index);
        if (it == decisions.decisions.end())
            return {{Code::invalid}, {}};
        std::rotate(decisions.decisions.begin(), it, it + 1);
    }
    PlanReceipt result;
    result.entries.reserve(entries.size());
    for (auto decision : decisions.decisions) {
        auto entry = std::exchange(entries[decision.index], {});
        entry.disposition = decision.disposition;
        if ((entry.mode != Mode::calendar &&
             decision.disposition == archive::Disposition::publish) ||
            decision.disposition == archive::Disposition::verify_published)
            entry.cold_payload.emplace(
                std::exchange(inventory.records[decision.index].plaintext, {}));
        result.entries.push_back(transfer::move(entry));
    }
    return result;
}
namespace {
using CoverageResult = std::variant<archive_range::MembershipReceipt, Receipt>;
CoverageResult verify_calendar_coverage(std::string root, std::string timezone,
                                        std::string raw) noexcept {
    fern::Cleansed body(transfer::move(raw));
    auto fields = task_fields(body.value, true, false);
    if (!fields || !fields->records)
        return Receipt{Code::invalid};
    archive_calendar::Query query{transfer::move(timezone), {}};
    query.timestamps.reserve(fields->records->size());
    for (std::size_t i = 0; i < fields->records->size(); ++i)
        query.timestamps.push_back(text_field(body.value, (*fields->records)[i].timestamp));
    auto dates = archive_calendar::resolve(transfer::move(query));
    if (dates.code != archive_calendar::Code::ok)
        return Receipt{dates.code == archive_calendar::Code::invalid_zone ? Code::invalid_timezone
                                                                          : Code::calendar_range};
    if (dates.days.size() != fields->records->size())
        return Receipt{Code::invalid};
    std::map<std::string, std::vector<archive_range::RecordKey>, std::less<>> groups;
    for (std::size_t i = 0; i < dates.days.size(); ++i) {
        auto row = (*fields->records)[i];
        auto source = text_field(body.value, row.source),
             identity = text_field(body.value, row.identity);
        if (!source || !identity)
            return Receipt{Code::invalid};
        groups[std::exchange(dates.days[i], {})].emplace_back(*transfer::move(source),
                                                              *transfer::move(identity));
    }
    archive_range::MembershipQuery membership{transfer::move(root), {}};
    membership.days.reserve(groups.size());
    for (auto g = groups.begin(); g != groups.end(); ++g)
        membership.days.push_back({g->first, std::exchange(g->second, {})});
    return archive_range::verify_membership(transfer::move(membership));
}
struct PendingGuard {
    std::vector<Pending> records;
    ~PendingGuard() {
        for (auto entry = records.begin(); entry != records.end(); ++entry)
            if (entry->cold_payload)
                OPENSSL_cleanse(entry->cold_payload->data(), entry->cold_payload->size());
    }
};
bool committed(Receipt receipt) noexcept {
    return receipt.code == Code::ok && receipt.extent == Extent::committed && !receipt.system &&
           !receipt.cleanup;
}
}
ReconcileReceipt Owner::reconcile_current(ReconcileQuery value) const noexcept {
    auto plan = classify(value.checkpoint);
    if (plan.receipt.code != Code::ok)
        return {ReconcileStage::admission, plan.receipt};
    PendingGuard entries{transfer::move(plan).entries};
    if (!value.ranges &&
        !std::ranges::all_of(
            entries.records, [](Mode mode) { return mode == Mode::legacy; }, &Pending::mode))
        return {ReconcileStage::range_contract, {Code::invalid}};
    ReconcileReceipt result;
    auto refuse = [](ReconcileReceipt partial, ReconcileStage stage, Receipt error,
                     archive_range::MembershipReceipt membership) {
        return ReconcileReceipt{stage, error, std::exchange(partial.joined, {}),
                                transfer::move(partial).legacy, transfer::move(membership)};
    };
    for (std::size_t i = 0; i < entries.records.size(); ++i) {
        auto* entry = &entries.records[i];
        if (entry->disposition == archive::Disposition::retire_covered) {
            auto receipt = retire_expected({entry->name, entry->digest});
            if (!committed(receipt))
                return refuse(transfer::move(result), ReconcileStage::retire, receipt, {});
            continue;
        }
        if (entry->disposition == archive::Disposition::overlap)
            return refuse(transfer::move(result), ReconcileStage::overlap, {Code::invalid}, {});
        if (entry->mode != Mode::calendar) {
            // Do not run a current-schema task ahead of an existing older plan.
            // Only the exact next legacy task crosses the cold conversion edge.
            result.legacy.entries.push_back(std::exchange(entries.records[i], {}));
            return refuse(transfer::move(result), ReconcileStage::legacy, {}, {});
        }
        if (entry->disposition == archive::Disposition::verify_published) {
            if (!entry->cold_payload)
                return refuse(transfer::move(result), ReconcileStage::admission, {Code::invalid},
                              {});
            auto coverage = verify_calendar_coverage(root_, entry->timezone,
                                                     std::exchange(*entry->cold_payload, {}));
            if (auto* error = std::get_if<Receipt>(&coverage))
                return refuse(transfer::move(result), ReconcileStage::admission, *error, {});
            auto receipt = std::get<archive_range::MembershipReceipt>(transfer::move(coverage));
            if (receipt.receipt.code != archive_range::Code::ok || !receipt.covered ||
                receipt.receipt.extent != archive_range::Extent::not_applied ||
                receipt.receipt.system || receipt.receipt.written) {
                return refuse(transfer::move(result), ReconcileStage::membership, {},
                              transfer::move(receipt));
            }
            auto retired = retire_expected({entry->name, entry->digest});
            if (!committed(retired))
                return refuse(transfer::move(result), ReconcileStage::retire, retired, {});
            continue;
        }
        if (entry->disposition != archive::Disposition::publish)
            return refuse(transfer::move(result), ReconcileStage::admission, {Code::invalid}, {});
        if (entry->state == archive::State::prepared) {
            auto now = archive_calendar::now();
            if (!now)
                return refuse(transfer::move(result), ReconcileStage::promotion,
                              {Code::unavailable}, {});
            auto promoted =
                promote({{entry->name, entry->digest}, value.checkpoint, now->epoch_seconds});
            if (!committed(promoted.receipt))
                return refuse(transfer::move(result), ReconcileStage::promotion, promoted.receipt,
                              {});
            entry->digest.assign(transfer::move(promoted).digest);
        }
        auto daily = complete_calendar({entry->operation, entry->digest});
        bool completed =
            daily.receipt.stage == TaskStage::complete && committed(daily.receipt.outbox);
        result.joined.push_back(transfer::move(daily));
        if (!completed)
            return refuse(transfer::move(result), ReconcileStage::calendar, {}, {});
    }
    return result;
}
RevisionReceipt Owner::promote(Promotion value) const noexcept {
    if (status_.code != Code::ok)
        return {status_, {}};
    if (!valid_name(value.expected.name))
        return {{Code::invalid}, {}};
    auto opened = directory(root_, true, false);
    if (!opened.failure.ok())
        return {failure(opened.failure), {}};
    auto current = read_opened(opened.value.outbox.get(), value.expected.name, key_->borrow());
    if (current.receipt.code != Code::ok)
        return {current.receipt, {}};
    fern::Cleansed raw(std::exchange(current.records.front().plaintext, {}));
    auto digest = digest_record(raw.value);
    if (!digest)
        return {{Code::unavailable}, {}};
    if (*digest != value.expected.digest)
        return {{Code::stale}, {}};
    auto checked = admit_record(value.expected.name, raw.value, transfer::move(digest), false);
    if (auto* error = std::get_if<Receipt>(&checked))
        return {*error, {}};
    auto admitted = std::get<AdmittedRecord>(transfer::move(checked));
    if (!authorizing_edge(admitted.batch.state))
        return {{Code::invalid}, {}};
    archive::Query query{std::exchange(value.checkpoint.incarnation, {}),
                         std::exchange(value.checkpoint.live, {}),
                         std::exchange(value.checkpoint.compact_ids, {}),
                         {}};
    query.batches.push_back(std::exchange(admitted.batch, {}));
    auto classified = archive::plan(transfer::move(query));
    if (classified.code != archive::Code::ok || classified.decisions.size() != 1 ||
        classified.decisions.front().disposition != archive::Disposition::publish)
        return {{Code::invalid}, {}};
    // This durable commit precedes any fallible calendar/partition preparation.
    // It changes only the owner state field, never the authenticated row bytes.
    raw.value.replace(admitted.state.first, admitted.state.last - admitted.state.first,
                      "\"committed\"");
    auto revised = digest_record(raw.value);
    if (!revised)
        return {{Code::unavailable}, {}};
    auto sealed = key_->borrow()->seal(std::exchange(raw.value, {}), value.timestamp,
                                       fern::max_wire_plaintext);
    if (auto* error = std::get_if<fern::Failure>(&sealed))
        return {crypto_failure(*error), {}};
    auto receipt = write_opened(opened.value.view(), transfer::move(value).expected.name,
                                std::get<std::string>(transfer::move(sealed)));
    if (receipt.code != Code::ok || receipt.extent != Extent::committed)
        return {receipt, {}};
    return {receipt, *transfer::move(revised)};
}
Receipt Owner::retire_expected(ExpectedRecord value) const noexcept {
    if (status_.code != Code::ok)
        return status_;
    if (!valid_name(value.name))
        return {Code::invalid};
    auto opened = directory(root_, true, false);
    if (!opened.failure.ok())
        return failure(opened.failure);
    auto current = read_opened(opened.value.outbox.get(), value.name, key_->borrow());
    if (current.receipt.code != Code::ok)
        return current.receipt;
    fern::Cleansed raw(std::exchange(current.records.front().plaintext, {}));
    auto digest = digest_record(raw.value);
    if (!digest)
        return {Code::unavailable};
    if (*digest != value.digest)
        return {Code::stale};
    return retire_opened(opened.value.view(), transfer::move(value).name);
}

Receipt prepare_daily_reader(std::string root) noexcept {
    auto layout = ensure_current_layout(root);
    if (layout.code != Code::ok)
        return layout;
    Descriptor parent(::pal::native_v1::posix::open_file(root.c_str(), O_RDONLY | O_DIRECTORY |
                                                                           O_CLOEXEC | O_NOFOLLOW));
    if (!parent.valid())
        return io(errno);
    auto data = open_child(parent.get(), "data", false);
    if (!data.failure.ok())
        return failure(data.failure);
    if (!data.value.valid())
        return {Code::stale};
    auto archive = open_child(data.value.get(), "conversation-history", true);
    if (!archive.failure.ok())
        return failure(archive.failure);
    return archive.value.valid() ? Receipt{} : Receipt{Code::stale};
}

Receipt Owner::stage(Stage value) const noexcept {
    fern::Cleansed authored(std::exchange(value.authored, {}));
    if (status_.code != Code::ok)
        return status_;
    auto fields = task_fields(authored.value, false, true);
    if (!fields || fields->version || fields->range_version || fields->plan ||
        text_field(authored.value, fields->operation) !=
            std::optional<std::string>(value.operation))
        return {Code::invalid};
    auto hashed = digest_record(value.operation);
    if (!hashed)
        return {Code::unavailable};
    auto name = *hashed + ".json";
    auto opened = directory(root_, true, true);
    if (!opened.failure.ok())
        return failure(opened.failure);
    if (value.require_current) {
        if (!value.ranges)
            return {Code::invalid};
        auto ready = layout_ready(opened.value.core.get());
        if (auto* error = std::get_if<Receipt>(&ready))
            return *error;
        if (!std::get<bool>(ready))
            return {Code::invalid};
    }
    auto key = key_->borrow();
    auto previous = read_opened(opened.value.outbox.get(), name, key);
    if (previous.receipt.code == Code::ok) {
        fern::Cleansed raw(std::exchange(previous.records.front().plaintext, {}));
        auto existing = admit_record(name, raw.value, {}, true);
        if (auto* error = std::get_if<Receipt>(&existing))
            return *error;
        auto const* admitted = &std::get<AdmittedRecord>(existing);
        if (value.require_current && admitted->pending.mode != Mode::calendar)
            return {Code::invalid};
        if (!same_authored(raw.value, admitted->authored, authored.value, fields->authored))
            return {Code::conflict};
        // A prior uncertain rename receipt is not acknowledged by equality
        // alone; join the actual directory synchronization before returning.
        return synchronize_opened(opened.value.view());
    }
    if (previous.receipt.code != Code::missing)
        return previous.receipt;
    std::string extra;
    if (!fields->state)
        extra.assign(",\"state\":\"prepared\"");
    if (value.ranges) {
        auto ready = layout_ready(opened.value.core.get());
        if (auto* error = std::get_if<Receipt>(&ready))
            return *error;
        if (std::get<bool>(ready))
            extra += ",\"range_version\":1,\"range_task_version\":1";
        else if (value.require_current)
            return {Code::invalid};
    }
    authored.value.insert(fields->end, extra);
    if (fields->state)
        authored.value.replace(fields->state->first, fields->state->last - fields->state->first,
                               "\"prepared\"");
    auto admitted = admit_record(name, authored.value, {}, false);
    if (auto* error = std::get_if<Receipt>(&admitted))
        return *error;
    auto sealed =
        key->seal(std::exchange(authored.value, {}), value.timestamp, fern::max_wire_plaintext);
    if (auto* error = std::get_if<fern::Failure>(&sealed))
        return crypto_failure(*error);
    return write_opened(opened.value.view(), transfer::move(name),
                        std::get<std::string>(transfer::move(sealed)));
}
Receipt Owner::stage_prepared(PreparedStage value) const noexcept {
    auto timestamp = archive_calendar::now();
    if (!timestamp)
        return {Code::unavailable};
    return stage({std::exchange(value.batch.operation, {}), std::exchange(value.batch.authored, {}),
                  timestamp->epoch_seconds, value.ranges});
}
Receipt Owner::stage_current(PreparedStage value) const noexcept {
    if (status_.code != Code::ok)
        return status_;
    if (!value.ranges)
        return {Code::invalid};
    auto layout = ensure_current_layout(root_);
    if (layout.code != Code::ok)
        return layout;
    auto timestamp = archive_calendar::now();
    if (!timestamp)
        return {Code::unavailable};
    return stage({std::exchange(value.batch.operation, {}), std::exchange(value.batch.authored, {}),
                  timestamp->epoch_seconds, true, true});
}
Receipt Owner::set_reset_target(ResetTarget value) const noexcept {
    if (status_.code != Code::ok)
        return status_;
    if (value.target.empty() || !valid_utf8(value.target))
        return {Code::invalid};
    auto hashed = digest_record(value.operation);
    if (!hashed)
        return {Code::unavailable};
    auto name = *hashed + ".json";
    auto opened = directory(root_, true, false);
    if (!opened.failure.ok())
        return failure(opened.failure);
    auto key = key_->borrow();
    auto previous = read_opened(opened.value.outbox.get(), name, key);
    if (previous.receipt.code != Code::ok)
        return previous.receipt;
    fern::Cleansed raw(std::exchange(previous.records.front().plaintext, {}));
    auto checked = admit_record(name, raw.value, {}, false);
    if (auto* error = std::get_if<Receipt>(&checked))
        return *error;
    auto admitted = std::get<AdmittedRecord>(transfer::move(checked));
    if (admitted.batch.kind != archive::Kind::reset || value.target == admitted.batch.source)
        return {Code::invalid};
    if (admitted.batch.target == value.target)
        return synchronize_opened(opened.value.view());
    // Only a prepared reset can acquire a different successor. Committed
    // publication authority cannot be retargeted after checkpoint admission.
    if (admitted.batch.state != archive::State::prepared)
        return {Code::conflict};
    auto target = Json(std::exchange(value.target, {})).dump();
    if (admitted.target)
        raw.value.replace(admitted.target->first, admitted.target->last - admitted.target->first,
                          target);
    else
        raw.value.insert(admitted.end, ",\"target_incarnation\":" + target);
    auto sealed =
        key->seal(std::exchange(raw.value, {}), value.timestamp, fern::max_wire_plaintext);
    if (auto* error = std::get_if<fern::Failure>(&sealed))
        return crypto_failure(*error);
    return write_opened(opened.value.view(), transfer::move(name),
                        std::get<std::string>(transfer::move(sealed)));
}

}
