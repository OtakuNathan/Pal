#include "pal_native/archive_range.hpp"
#include "io.hpp"
#include <array>
#include <cstring>
#if defined(PAL_NATIVE_REQUIRE_MANIFEST_NOEXCEPT) && (defined(__EXCEPTIONS) || defined(_CPPUNWIND))
#error Archive range must compile without exceptions
#endif

namespace pal::native_v1::persistence::archive_range {
namespace {
using ::pal::native_v1::persistence::Descriptor;
using ::pal::native_v1::persistence::Failure;
using ::pal::native_v1::persistence::Outcome;
constexpr std::size_t anchor_limit = 4096, chunk_size = 65536;
constexpr std::uint64_t offset_limit = static_cast<std::uint64_t>(std::numeric_limits<off_t>::max());
Receipt refused(Code code, int system = 0, Extent extent = Extent::not_applied, std::uint64_t written = 0) noexcept {
  return {code, extent, system, written, {}};
}
Receipt failure(Failure value) noexcept {
  using StorageCode = ::pal::native_v1::persistence::Code;
  return refused(value.code == StorageCode::busy ? Code::busy : value.code == StorageCode::invalid ? Code::invalid : Code::io, value.system);
}
bool valid_day(std::string_view value) noexcept {
  if(value == "undated") return true;
  if(value.size() != 10 || value[4] != '-' || value[7] != '-') return false;
  for(std::size_t i = 0; i < value.size(); ++i)
    if(i != 4 && i != 7 && (value[i] < '0' || value[i] > '9')) return false;
  return true;
}
bool valid_digest(std::string_view value) noexcept {
  return value.size() == 64 && std::ranges::all_of(value, [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}
Outcome<Descriptor> archive_directory(std::string root, bool write) noexcept {
  using StorageCode = ::pal::native_v1::persistence::Code;
  if(root.empty() || root.find('\0') != std::string::npos) return {{StorageCode::invalid}};
  Descriptor parent(::open(root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
  if(!parent.valid()) return errno == ENOENT && !write ? Outcome<Descriptor>{} : Outcome<Descriptor>{io_failure()};
  auto data = open_child(parent.get(), "data", write);
  if(!data.failure.ok() || !data.value.valid()) return data;
  auto archive = open_child(data.value.get(), "conversation-history", write);
  if(!archive.failure.ok() || !archive.value.valid()) return archive;
  if(::flock(archive.value.get(), (write ? LOCK_EX : LOCK_SH) | LOCK_NB) != 0)
    return errno == EWOULDBLOCK || errno == EAGAIN ? Outcome<Descriptor>{{StorageCode::busy, errno}} : Outcome<Descriptor>{io_failure()};
  if(write && ::fchmod(archive.value.get(), 0700) != 0) return {io_failure()};
  return archive;
}
Stamp stamp(Fingerprint value) noexcept { return {value.device, value.inode, value.size, value.mseconds, value.mnano, value.cseconds, value.cnano}; }
// Local stack-only read; the offset is checked against the opened extent.
bool read_at(int fd, std::span<unsigned char> bytes, std::uint64_t offset) noexcept {
  std::size_t done = 0;
  while(done != bytes.size()) {
    auto got = ::pread(fd, bytes.data() + done, bytes.size() - done, static_cast<off_t>(offset + done));
    if(got < 0 && errno == EINTR) continue;
    if(got <= 0) {
      if(!got) errno = EIO;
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
  if(count && !read_at(fd, bytes, end - count)) return refused(Code::io, errno);
  auto hashed = sha256(bytes);
  if(!hashed.failure.ok()) return refused(Code::digest_unavailable);
  Receipt result;
  result.boundary = {identity, hex(hashed.value), !count || bytes.back() == '\n'};
  return result;
}
Receipt current_boundary(int fd) noexcept {
  auto info = fingerprint(fd, 0);
  if(!info.failure.ok()) return failure(info.failure);
  return boundary(fd, stamp(info.value), info.value.size);
}
}

Receipt probe(Probe value) noexcept {
  if(!valid_day(value.day)) return refused(Code::invalid);
  auto opened = archive_directory(std::move(value.root), false);
  if(!opened.failure.ok()) return failure(opened.failure);
  if(!opened.value.valid()) return boundary(-1, {}, 0);
  auto name = value.day + ".jsonl";
  Descriptor file(::openat(opened.value.get(), name.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
  if(!file.valid()) return errno == ENOENT ? boundary(-1, {}, 0) : refused(Code::io, errno);
  return current_boundary(file.get());
}

Receipt publish(Publish value) noexcept {
  if(!valid_day(value.day) || !value.base.complete || !valid_digest(value.base.anchor) || !valid_digest(value.digest) || value.content.empty() ||
     value.content.back() != '\n')
    return refused(Code::invalid);
  auto start = value.base.stamp ? value.base.stamp->size : 0;
  if(start > offset_limit || value.content.size() > offset_limit - start) return refused(Code::invalid);
  auto end = start + value.content.size();
  auto hashed = sha256(std::span(reinterpret_cast<unsigned char const*>(value.content.data()), value.content.size()));
  if(!hashed.failure.ok()) return refused(Code::digest_unavailable);
  if(hex(hashed.value) != value.digest) return refused(Code::invalid);
  if(!start) {
    auto empty = boundary(-1, {}, 0);
    if(empty.code != Code::ok) return empty;
    if(empty.boundary.anchor != value.base.anchor) return refused(Code::invalid);
  }
  auto opened = archive_directory(std::move(value.root), true);
  if(!opened.failure.ok()) return failure(opened.failure);
  auto name = value.day + ".jsonl";
  auto dir = opened.value.get();
  Descriptor file(::openat(dir, name.c_str(), O_RDWR | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
  if(!file.valid()) {
    if(errno != ENOENT) return refused(Code::io, errno);
    if(value.base.stamp) return refused(Code::conflict);
    file = Descriptor(::openat(dir, name.c_str(), O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
    if(!file.valid()) return refused(errno == EEXIST ? Code::conflict : Code::io, errno);
  }
  auto info = fingerprint(file.get(), 0);
  if(!info.failure.ok()) return failure(info.failure);
  auto actual = stamp(info.value);
  if(actual.size < start) return refused(Code::conflict);
  if(value.base.stamp &&
     (actual.device != value.base.stamp->device || actual.inode != value.base.stamp->inode || (actual.size == start && actual != *value.base.stamp)))
    return refused(Code::conflict);
  auto prefix = boundary(file.get(), {}, start);
  if(prefix.code != Code::ok) return prefix;
  if(prefix.boundary.anchor != value.base.anchor || !prefix.boundary.complete) return refused(Code::conflict);
  // A resurrected already-complete task may precede later appends.
  // Verify only its exact range; never touch the later bytes.
  auto existing = std::min<std::uint64_t>(actual.size - start, value.content.size());
  std::array<unsigned char, chunk_size> buffer;
  std::uint64_t checked = 0;
  while(checked < existing) {
    auto count = static_cast<std::size_t>(std::min<std::uint64_t>(buffer.size(), existing - checked));
    if(!read_at(file.get(), std::span(buffer).first(count), start + checked)) return refused(Code::io, errno);
    if(std::memcmp(buffer.data(), value.content.data() + checked, count) != 0) return refused(Code::conflict);
    checked += count;
  }
  std::uint64_t written = 0;
  while(existing + written < value.content.size()) {
    auto remaining = static_cast<std::size_t>(std::min<std::uint64_t>(chunk_size, value.content.size() - existing - written));
    auto count = ::pwrite(file.get(), value.content.data() + existing + written, remaining, static_cast<off_t>(actual.size + written));
    if(count < 0 && errno == EINTR) continue;
    if(count <= 0) return refused(Code::io, count ? errno : EIO, existing + written ? Extent::unknown : Extent::not_applied, written);
    written += static_cast<std::uint64_t>(count);
  }
  // A complete matching range is re-synchronized before acknowledging a
  // retry. No separate in-memory publication state can claim commitment.
  if(::fsync(file.get()) != 0 || ::fsync(dir) != 0) return refused(Code::io, errno, Extent::unknown, written);
  auto result = current_boundary(file.get());
  if(result.code != Code::ok) return refused(result.code, result.system, Extent::committed, written);
  if(!result.boundary.stamp || result.boundary.stamp->size < end || (written && result.boundary.stamp->size != end) ||
     (result.boundary.stamp->size == end && !result.boundary.complete))
    return refused(Code::conflict, 0, Extent::unknown, written);
  if(auto error = file.close()) return refused(Code::io, error, Extent::committed, written);
  result.extent = Extent::committed;
  result.written = written;
  return result;
}
}
