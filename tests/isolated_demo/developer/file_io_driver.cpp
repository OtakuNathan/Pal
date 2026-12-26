#include "file_io.hpp"
#include <cstdio>
#include <cstdlib>
#include <fstream>
#ifndef _WIN32
#include <sys/stat.h>
#endif
#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) && (defined(__cpp_exceptions) || defined(__EXCEPTIONS))
#error "File I/O backend must compile with exceptions disabled"
#endif
namespace io = pal::native_v1::execution::file_io;
namespace fs = std::filesystem;
#define CHECK(x)                                                                                                                                               \
  do {                                                                                                                                                         \
    if(!(x)) {                                                                                                                                                 \
      std::fprintf(stderr, "file io %d: %s\n", __LINE__, #x);                                                                                                  \
      std::abort();                                                                                                                                            \
    }                                                                                                                                                          \
  } while(false)
io::Result run(fs::path path, io::Mode mode = io::Mode::read) {
  pal::native_v1::execution::OwnerCell<io::State> owner(
      io::Request{{pal::native_v1::execution::file_commit::path_bytes(path)}, static_cast<std::uint64_t>(mode)});
  return owner.write([](io::State& state) {
    CHECK(state.phase.dispatch<io::Phase::Event::Queue>());
    io::perform(&state);
    CHECK(state.phase.state() == io::Phase::State::Ready);
    CHECK(state.phase.dispatch<io::Phase::Event::Join>());
    return std::move(state.result);
  });
}
void write(fs::path const& path, std::string const& content) {
  std::ofstream output(path, std::ios::binary);
  output.write(content.data(), static_cast<std::streamsize>(content.size()));
  CHECK(output.good());
}
std::string_view bytes(io::Result const& value) { return {value.data.bytes.get() ? value.data.bytes.get() : "", value.data.size}; }
int main() {
  auto pattern = (fs::temp_directory_path() / "pal-io-XXXXXX").string();
  uv_fs_t directory{};
  CHECK(uv_fs_mkdtemp(nullptr, &directory, pattern.c_str(), nullptr) == 0);
  const fs::path root(directory.path);
  uv_fs_req_cleanup(&directory);
  const auto path = root / "file";
  std::string large(65535, 'x');
  large += "\xf0\x9f\x98\x80\r\n";
  large.append(400000, 'z');
  std::string unicode = "\xef\xbb\xbf"
                        "你好\r\n\r";
  unicode.append("\0\n", 2);
  for(auto const& content : {std::string{}, unicode, large}) {
    write(path, content);
    auto result = run(path);
    CHECK(result.stage == io::Stage::none && result.kind == io::Kind::file && bytes(result) == content && result.file_size == content.size());
    auto info = run(path, io::Mode::stat);
    CHECK(info.stage == io::Stage::none && info.kind == io::Kind::file && info.file_size == result.file_size && info.mtime_ns == result.mtime_ns);
  }
  for(auto const& content : {std::string("\xc0\xaf", 2), std::string("\xed\xa0\x80", 3), std::string("\xf4\x90\x80\x80", 4), std::string("\xe2\x82", 2)}) {
    write(path, content);
    auto result = run(path);
    CHECK(result.stage == io::Stage::encoding && bytes(result) == content);
  }
  CHECK(run(root).stage == io::Stage::kind);
  CHECK(run(root, io::Mode::stat).kind == io::Kind::directory);
  auto absent = run(root / "absent");
  CHECK(absent.stage == io::Stage::open && absent.error == UV_ENOENT && absent.data.size == 0);
  auto missing = run(path / "nested", io::Mode::stat);
  CHECK(missing.stage == io::Stage::metadata && missing.error == UV_ENOTDIR);
  CHECK(run(root / "new" / "nested", io::Mode::mkdir).stage == io::Stage::none);
  CHECK(fs::is_directory(root / "new" / "nested"));
  CHECK(run(path, io::Mode::mkdir).error == UV_EEXIST);
  CHECK(run("relative").stage == io::Stage::invalid);
  CHECK(run(path, static_cast<io::Mode>(3)).stage == io::Stage::invalid);
#ifndef _WIN32
  auto fifo = root / "fifo";
  CHECK(::mkfifo(fifo.c_str(), 0600) == 0);
  CHECK(run(fifo).stage == io::Stage::kind); // Opening an unpaired FIFO must not block.
  auto raw_name = root / std::string("raw-\xff", 5);
  write(raw_name, "raw-name");
  CHECK(bytes(run(raw_name)) == "raw-name");
  auto link = root / "link";
  fs::create_symlink(raw_name, link);
  CHECK(bytes(run(link)) == "raw-name");
#endif
  std::error_code cleanup;
  fs::remove_all(root, cleanup);
  CHECK(!cleanup);
}
