#include "pal_native/archive_outbox.hpp"
#include "io.hpp"
#include "../security/fernet.hpp"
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
constexpr auto envelope_limit = ((fern::max_wire_plaintext + fern::prefix_size + fern::block_size + fern::tag_size + 2) / 3) * 4 + 1024;
Receipt io(int error = errno, Extent extent = Extent::not_applied, int cleanup = 0) noexcept { return {Code::io, extent, error, cleanup}; }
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
bool valid_root(std::string_view root) noexcept { return !root.empty() && root.find('\0') == root.npos; }
bool valid_name(std::string_view name) noexcept {
  return name.size() == 69 && name.ends_with(".json") &&
         std::ranges::all_of(name.substr(0, 64), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}
struct Directory {
  Descriptor core, outbox;
};
Outcome<Directory> directory(std::string root, bool write, bool create) noexcept {
  if(!valid_root(root)) return {{StorageCode::invalid}};
  Descriptor parent(::open(root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
  if(!parent.valid()) return errno == ENOENT && !create ? Outcome<Directory>{} : Outcome<Directory>{io_failure()};
  auto data = open_child(parent.get(), "data", create);
  if(!data.failure.ok() || !data.value.valid()) return {data.failure};
  auto core = open_child(data.value.get(), "core", create);
  if(!core.failure.ok() || !core.value.valid()) return {core.failure};
  auto outbox = open_child(core.value.get(), "history-outbox", create);
  if(!outbox.failure.ok() || !outbox.value.valid()) return {outbox.failure};
  if(::flock(outbox.value.get(), (write ? LOCK_EX : LOCK_SH) | LOCK_NB) != 0)
    return errno == EWOULDBLOCK || errno == EAGAIN ? Outcome<Directory>{{StorageCode::busy, errno}} : Outcome<Directory>{io_failure()};
  return {{}, {std::move(core.value), std::move(outbox.value)}};
}
Inventory inventory_opened(int dir) noexcept {
  if(dir < 0) return {};
  int duplicate = ::openat(dir, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if(duplicate < 0) return {io(), {}};
  auto* stream = ::fdopendir(duplicate);
  if(!stream) {
    auto result = io();
    (void)::close(duplicate);
    return {result, {}};
  }
  Inventory out;
  int error = 0;
  for(;;) {
    errno = 0;
    auto* item = ::readdir(stream);
    if(!item) {
      error = errno;
      break;
    }
    std::string_view name(item->d_name);
    if(name.ends_with(".json")) out.names.emplace_back(name);
  }
  if(::closedir(stream) != 0 && !error) error = errno;
  if(error) return {io(error), {}};
  std::sort(out.names.begin(), out.names.end());
  return out;
}
ReadReceipt read_opened(int dir, std::string name, fern::Key const& key) noexcept {
  if(!valid_name(name)) return {{Code::invalid}, {}};
  if(dir < 0) return {{Code::missing}, {}};
  Descriptor file(::openat(dir, name.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
  if(!file.valid()) return errno == ENOENT ? ReadReceipt{{Code::missing}, {}} : ReadReceipt{io(), {}};
  auto info = fingerprint(file.get(), 0);
  if(!info.failure.ok()) return {failure(info.failure), {}};
  if(!info.value.size) return {{Code::invalid}, {}};
  if(info.value.size > envelope_limit) return {{Code::limit}, {}};
  Bytes bytes(info.value.size);
  if(!read_all(file.get(), bytes)) return {io(), {}};
  auto envelope = Json::parse(bytes, nullptr, false);
  if(!envelope.is_object() || envelope.size() != 2 || !envelope.contains("schema_version") || envelope["schema_version"] != 1 ||
     !envelope.contains("ciphertext") || !envelope["ciphertext"].is_string())
    return {{Code::invalid}, {}};
  auto opened = key.open(std::move(envelope["ciphertext"].get_ref<std::string&>()), fern::max_wire_plaintext);
  if(auto* error = std::get_if<fern::Failure>(&opened)) return {crypto_failure(*error), {}};
  ReadReceipt out;
  out.records.push_back({std::move(name), std::move(std::get<std::string>(opened))});
  return out;
}
Receipt write_opened(Directory const& dirs, std::string name, std::string token) noexcept {
  // Token alphabet is generated by the existing Fernet implementation;
  // the old outer envelope schema remains exactly the same JSON object.
  auto payload = Json{{"schema_version", 1}, {"ciphertext", std::move(token)}}.dump();
  auto nonce = random_hash();
  if(!nonce.failure.ok()) return failure(nonce.failure);
  auto temporary = "." + name + "." + hex(nonce.value) + ".tmp";
  auto dir = dirs.outbox.get();
  Descriptor output(::openat(dir, temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
  if(!output.valid()) return io();
  Receipt result;
  if(!write_all(output.get(), std::span(reinterpret_cast<unsigned char const*>(payload.data()), payload.size()), 0) || ::fsync(output.get()) != 0)
    result = io();
  if(auto error = output.close(); error && result.code == Code::ok) result = io(error);
  if(result.code == Code::ok && ::renameat(dir, temporary.c_str(), dir, name.c_str()) != 0) result = io();
  if(result.code != Code::ok) {
    if(::unlinkat(dir, temporary.c_str(), 0) != 0 && errno != ENOENT) result.cleanup = errno;
    return result;
  }
  if(::fsync(dir) != 0 || ::fsync(dirs.core.get()) != 0) return io(errno, Extent::unknown);
  return {Code::ok, Extent::committed};
}
}
struct Owner::KeyState {
  fern::Key value;
  explicit KeyState(fern::Key key) noexcept : value(std::move(key)) {}
};
Owner::Owner(std::string root, std::vector<unsigned char> master) noexcept : root_(std::move(root)) {
  fern::Cleansed secret(std::move(master));
  if(!valid_root(root_) || secret.value.size() != 32) {
    status_.code = Code::invalid;
    return;
  }
  fern::Cleansed derived(Bytes(32));
  unsigned int length = 0;
  if(!HMAC(EVP_sha256(), secret.value.data(), 32, reinterpret_cast<unsigned char const*>(purpose.data()), purpose.size(), derived.value.data(), &length) ||
     length != 32) {
    status_.code = Code::unavailable;
    return;
  }
  auto key = fern::Key::from_bytes(std::move(derived.value));
  if(auto* error = std::get_if<fern::Failure>(&key)) {
    status_ = crypto_failure(*error);
    return;
  }
  key_ = std::make_unique<KeyState>(std::move(std::get<fern::Key>(key)));
}
Owner::~Owner() = default;
Inventory inventory(std::string root) noexcept {
  auto opened = directory(std::move(root), false, false);
  if(!opened.failure.ok()) return {failure(opened.failure), {}};
  return inventory_opened(opened.value.outbox.get());
}
Receipt exists(NameQuery value) noexcept {
  if(!valid_name(value.name)) return {Code::invalid};
  auto opened = directory(std::move(value.root), false, false);
  if(!opened.failure.ok()) return failure(opened.failure);
  if(!opened.value.outbox.valid()) return {Code::missing};
  auto present = entry_exists(opened.value.outbox.get(), value.name.c_str());
  if(!present.failure.ok()) return failure(present.failure);
  return {present.value ? Code::ok : Code::missing};
}
Receipt synchronize(std::string root) noexcept {
  auto opened = directory(std::move(root), true, false);
  if(!opened.failure.ok()) return failure(opened.failure);
  if(!opened.value.outbox.valid()) return {Code::missing};
  if(::fsync(opened.value.outbox.get()) != 0 || ::fsync(opened.value.core.get()) != 0) return io(errno, Extent::unknown);
  return {Code::ok, Extent::committed};
}
Receipt retire(NameQuery value) noexcept {
  if(!valid_name(value.name)) return {Code::invalid};
  auto opened = directory(std::move(value.root), true, false);
  if(!opened.failure.ok()) return failure(opened.failure);
  if(!opened.value.outbox.valid()) return {Code::missing};
  if(::unlinkat(opened.value.outbox.get(), value.name.c_str(), 0) != 0) return errno == ENOENT ? Receipt{Code::missing} : io();
  if(::fsync(opened.value.outbox.get()) != 0) return io(errno, Extent::unknown);
  return {Code::ok, Extent::committed};
}
ReadReceipt Owner::read(std::string name) const noexcept {
  if(status_.code != Code::ok) return {status_, {}};
  auto opened = directory(root_, false, false);
  if(!opened.failure.ok()) return {failure(opened.failure), {}};
  return read_opened(opened.value.outbox.get(), std::move(name), key_->value);
}
ReadReceipt Owner::read_all() const noexcept {
  if(status_.code != Code::ok) return {status_, {}};
  auto opened = directory(root_, false, false);
  if(!opened.failure.ok()) return {failure(opened.failure), {}};
  auto names = inventory_opened(opened.value.outbox.get());
  if(names.receipt.code != Code::ok) return {names.receipt, {}};
  if(!std::ranges::all_of(names.names, [](auto const& name) { return valid_name(name); })) return {{Code::invalid}, {}};
  ReadReceipt out;
  out.records.reserve(names.names.size());
  for(auto& name : names.names) {
    auto read = read_opened(opened.value.outbox.get(), std::move(name), key_->value);
    if(read.receipt.code != Code::ok) {
      for(auto& record : out.records) OPENSSL_cleanse(record.plaintext.data(), record.plaintext.size());
      return {read.receipt, {}};
    }
    out.records.push_back(std::move(read.records.front()));
  }
  return out;
}
Receipt Owner::write(Write value) const noexcept {
  fern::Cleansed plaintext(std::move(value.plaintext));
  if(status_.code != Code::ok) return status_;
  if(plaintext.value.empty()) return {Code::invalid};
  auto digest = sha256(std::span(reinterpret_cast<unsigned char const*>(value.operation.data()), value.operation.size()));
  if(!digest.failure.ok()) return failure(digest.failure);
  auto sealed = key_->value.seal(std::move(plaintext.value), value.timestamp, fern::max_wire_plaintext);
  if(auto* error = std::get_if<fern::Failure>(&sealed)) return crypto_failure(*error);
  auto opened = directory(root_, true, true);
  if(!opened.failure.ok()) return failure(opened.failure);
  return write_opened(opened.value, hex(digest.value) + ".json", std::move(std::get<std::string>(sealed)));
}
}
