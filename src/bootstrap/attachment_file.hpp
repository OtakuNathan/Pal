#pragma once
#include "../include/pal_native/interop/posix/open/file.hpp"
#include "../include/pal_native/transfer.hpp"
#include "local_resident_text.hpp"
#include <openssl/evp.h>
#include <array>
#include <cerrno>
#include <cstdlib>
#include <uv.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace pal::native_v1::bootstrap::attachment_file {
inline std::string infer_mime(std::string path) {
  auto pos = path.find_last_of('.');
  if(pos == path.npos) return {};
  auto ext = path.substr(pos + 1);
  for(auto it = ext.begin(); it != ext.end(); ++it)
    if(*it >= 'A' && *it <= 'Z') *it += 'a' - 'A';
  static constexpr std::pair<std::string_view, std::string_view> types[] = {{"png", "image/png"},
                                                                            {"jpg", "image/jpeg"},
                                                                            {"jpeg", "image/jpeg"},
                                                                            {"webp", "image/webp"},
                                                                            {"gif", "image/gif"},
                                                                            {"svg", "image/svg+xml"},
                                                                            {"pdf", "application/pdf"},
                                                                            {"txt", "text/plain"},
                                                                            {"md", "text/markdown"},
                                                                            {"csv", "text/csv"},
                                                                            {"json", "application/json"},
                                                                            {"zip", "application/zip"},
                                                                            {"html", "text/html"},
                                                                            {"htm", "text/html"},
                                                                            {"mp3", "audio/mpeg"},
                                                                            {"wav", "audio/x-wav"},
                                                                            {"mp4", "video/mp4"},
                                                                            {"py", "text/x-python"},
                                                                            {"docx", "application/vnd.openxmlformats-officedocument.wordprocessingml.document"},
                                                                            {"xlsx", "application/vnd.openxmlformats-officedocument.spreadsheetml.sheet"}};
  for(auto item : types)
    if(item.first == ext) return std::string(item.second);
  return {};
}
inline PreparedAttachment digest(int fd, struct stat before, TaskAttachment file) {
  using F = AttachmentFailure;
  struct stat after{};
  if(::fstat(fd, &after)) return F::io;
  if(!S_ISREG(after.st_mode) || before.st_dev != after.st_dev || before.st_ino != after.st_ino) return F::changed;
  std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), EVP_MD_CTX_free);
  if(!ctx || EVP_DigestInit_ex(ctx.get(), EVP_sha256(), nullptr) != 1) return F::crypto;
  std::array<unsigned char, 65536> buf;
  auto remaining = after.st_size;
  while(remaining > 0) {
    auto n = ::read(fd, buf.data(), static_cast<std::size_t>(std::min<off_t>(remaining, buf.size())));
    if(n < 0 && errno == EINTR) continue;
    if(n < 0) return F::io;
    if(!n) return F::changed;
    if(EVP_DigestUpdate(ctx.get(), buf.data(), static_cast<std::size_t>(n)) != 1) return F::crypto;
    remaining -= n;
  }
  if(::fstat(fd, &before)) return F::io;
  if(before.st_size != after.st_size || before.st_mtime != after.st_mtime) return F::changed;
  std::array<unsigned char, 32> hash{};
  if(EVP_DigestFinal_ex(ctx.get(), hash.data(), nullptr) != 1) return F::crypto;
  constexpr char hex[] = "0123456789abcdef";
  for(auto c : hash) {
    file.sha256 += hex[c >> 4];
    file.sha256 += hex[c & 15];
  }
  return transfer::move(file);
}
inline PreparedAttachment prepare(TaskAttachment file) {
  using F = AttachmentFailure;
  if(file.path.starts_with("~/")) {
    auto home = std::getenv("HOME");
    if(!home || !*home) return F::invalid;
    file.path.replace(0, 1, home);
  }
  // The synchronous request owns the canonical path until cleanup.
  uv_fs_t resolved{};
  int status = uv_fs_realpath(nullptr, &resolved, file.path.c_str(), nullptr);
  if(!status) file.path.assign(static_cast<char const*>(uv_fs_get_ptr(&resolved)));
  uv_fs_req_cleanup(&resolved);
  if(status) return status == UV_ENOENT || status == UV_ENOTDIR ? F::missing : F::io;
  if(!ir::valid_utf8(file.path)) return F::invalid;
  if(file.name.empty()) file.name.assign(file.path.substr(file.path.rfind('/') + 1));
  if(file.mime.empty()) file.mime.assign(infer_mime(file.path));
  struct stat before{};
  if(::stat(file.path.c_str(), &before)) return F::io;
  if(!S_ISREG(before.st_mode)) return F::missing;
  int fd = ::pal::native_v1::posix::open_file(file.path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
  if(fd < 0) return F::io;
  auto result = digest(fd, before, transfer::move(file));
  if(::close(fd) != 0) return F::io;
  return result;
}
}
