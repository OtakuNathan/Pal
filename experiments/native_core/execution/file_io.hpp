#pragma once
#include "file_commit.hpp"
#include <cstring>
#include <new>
#define SM_DEF "file_io_phase.inc"
#include "jacquard/machine.hpp"
namespace pal::native_v1::execution::file_io {
using file_commit::require;
struct Phase final : jacquard::FileIoPhase::Machine<Phase> {
  struct Rules {
    template <State F, Event E, State T> constexpr bool operator()(trans_t<F, E, T>, Phase&) const noexcept { return true; }
  };
  using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
};
static_assert(Phase::validate_rulebook());
enum class Mode : std::uint64_t { read, stat, mkdir };
enum class Stage : std::uint64_t { none, invalid, open, metadata, kind, read, close, encoding, allocation, capacity, submission, backend, mkdir, cancelled };
enum class Kind : std::uint64_t { other, file, directory };
struct Request {
  file_commit::Bytes path;
  std::uint64_t mode;
};
struct Buffer {
  std::unique_ptr<char[]> bytes;
  std::size_t size = 0, capacity = 0;
  bool append(char const* source, std::size_t count) noexcept {
    constexpr auto maximum = static_cast<std::size_t>(std::numeric_limits<std::ptrdiff_t>::max());
    if(count > maximum - size) return false;
    auto needed = size + count;
    if(needed > capacity) {
      auto next = capacity ? capacity : std::size_t{65536};
      while(next < needed) next = next > maximum / 2 ? needed : next * 2;
      std::unique_ptr<char[]> replacement(new(std::nothrow) char[next]);
      if(!replacement) return false;
      if(size) std::memcpy(replacement.get(), bytes.get(), size);
      bytes = std::move(replacement);
      capacity = next;
    }
    if(count) std::memcpy(bytes.get() + size, source, count);
    size = needed;
    return true;
  }
};
struct Result {
  file_cancellation::Kind cancellation = file_cancellation::Kind::none;
  bool work_started = false;
  Stage stage = Stage::none;
  int error = 0;
  Kind kind = Kind::other;
  std::int64_t mtime_ns = 0;
  std::uint64_t file_size = 0;
  Buffer data;
};
struct State {
  Request request;
  Phase phase;
  Result result;
  explicit State(Request value) noexcept : request(std::move(value)) {}
};
inline void fail(State& state, Stage stage, int error) noexcept {
  state.result.stage = stage;
  state.result.error = error;
  // Encoding failure retains only the bytes needed to construct the exact
  // Python UnicodeDecodeError. I/O/allocation failure never publishes a prefix.
  if(stage != Stage::encoding) state.result.data = {};
}
inline bool metadata(State& state, uv_stat_t const& info) noexcept {
  state.result.kind = file_commit::regular(info) ? Kind::file : file_commit::directory(info) ? Kind::directory : Kind::other;
  constexpr auto scale = std::int64_t{1000000000};
  auto seconds = info.st_mtim.tv_sec;
  auto nanos = info.st_mtim.tv_nsec;
  constexpr auto maximum = std::numeric_limits<std::int64_t>::max();
  if(seconds < std::numeric_limits<std::int64_t>::min() / scale || seconds > maximum / scale || nanos < 0 || nanos >= scale ||
     seconds * scale > maximum - nanos) {
    fail(state, Stage::metadata, UV_EOVERFLOW);
    return false;
  }
  state.result.mtime_ns = seconds * scale + nanos;
  state.result.file_size = info.st_size;
  return true;
}
inline void read(State& state) noexcept {
  state.result.work_started = true;
  int flags = O_RDONLY;
#ifdef O_NONBLOCK
  flags |= O_NONBLOCK;
#endif
  auto code = file_commit::fs(
      [&](uv_fs_t* request) noexcept { return uv_fs_open(nullptr, request, state.request.path.value.c_str(), file_commit::binary_flags(flags), 0, nullptr); });
  if(code < 0) {
    fail(state, Stage::open, code);
    return;
  }
  file_commit::Descriptor descriptor(code);
  uv_fs_t inspected{};
  code = uv_fs_fstat(nullptr, &inspected, descriptor.value, nullptr);
  const auto info = inspected.statbuf;
  uv_fs_req_cleanup(&inspected);
  if(code < 0) {
    fail(state, Stage::metadata, code);
    return;
  }
  if(!metadata(state, info)) return;
  if(state.result.kind != Kind::file) {
    fail(state, Stage::kind, state.result.kind == Kind::directory ? UV_EISDIR : UV_EINVAL);
    return;
  }
  std::array<char, 65536> bytes;
  file_commit::Utf8 utf8;
  for(;;) {
    auto buffer = uv_buf_init(bytes.data(), static_cast<unsigned>(bytes.size()));
    const auto count = file_commit::fs([&](uv_fs_t* request) noexcept { return uv_fs_read(nullptr, request, descriptor.value, &buffer, 1, -1, nullptr); });
    if(count == UV_EINTR) continue;
    if(count < 0) {
      fail(state, Stage::read, static_cast<int>(count));
      break;
    }
    if(count == 0) {
      if(utf8.left) fail(state, Stage::encoding, UV_EILSEQ);
      break;
    }
    const auto length = static_cast<std::size_t>(count);
    if(length > static_cast<std::size_t>(std::numeric_limits<std::ptrdiff_t>::max()) - state.result.data.size) {
      fail(state, Stage::capacity, UV_EFBIG);
      break;
    }
    if(!state.result.data.append(bytes.data(), length)) {
      fail(state, Stage::allocation, UV_ENOMEM);
      break;
    }
    for(std::size_t index = 0; index < length; ++index) utf8.consume(static_cast<unsigned char>(bytes[index]));
    if(!utf8.valid) {
      fail(state, Stage::encoding, UV_EILSEQ);
      break;
    }
  }
  if(auto closed = descriptor.close(); closed < 0) fail(state, Stage::close, closed);
}
inline void perform(State& state) {
  require(state.phase.dispatch<Phase::Event::Start>());
  auto const& request = state.request;
  if(request.mode > static_cast<std::uint64_t>(Mode::mkdir) || request.path.value.empty() || request.path.value.find('\0') != std::string::npos ||
     !file_commit::native_path(request.path.value).is_absolute())
    fail(state, Stage::invalid, UV_EINVAL);
  else if(request.mode == static_cast<std::uint64_t>(Mode::read)) read(state);
  else if(request.mode == static_cast<std::uint64_t>(Mode::stat)) {
    uv_stat_t info{};
    const auto code = file_commit::stat(request.path.value, info);
    if(code < 0) fail(state, Stage::metadata, code);
    else (void)metadata(state, info);
  } else {
    const auto code = file_commit::mkdirs(file_commit::native_path(request.path.value), 0777);
    if(code < 0) fail(state, Stage::mkdir, code);
  }
  require(state.phase.dispatch<Phase::Event::Finish>());
}
}
