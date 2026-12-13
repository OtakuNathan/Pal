#include "package_artifact.hpp"
#include "../persistence/io.hpp"
#include <filesystem>
#include <cstdio>

namespace pal::native_v1::config::packages::artifact {
namespace {
using persistence::Descriptor;
using Error = std::optional<Failure>;
// Every directory is opened relative to the private staging root. The
// manifest and payload bytes are the same values that passed inspection.
Error write_entry(int parent, std::string_view name, std::string_view bytes) {
  Descriptor child;
  for(auto slash = name.find('/'); slash != name.npos; slash = name.find('/')) {
    auto node = persistence::open_child(parent, std::string(name.substr(0, slash)).c_str(), true);
    if(!node.failure.ok()) return Failure{"Package directory staging failed", node.failure.system};
    child = std::move(node.value);
    parent = child.get();
    name.remove_prefix(slash + 1);
  }
  Descriptor output(::openat(parent, std::string(name).c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
  if(!output.valid()) return Failure{"Package entry staging failed", errno};
  if(!persistence::write_all(output.get(), {reinterpret_cast<unsigned char const*>(bytes.data()), bytes.size()}, 0) || ::fsync(output.get()))
    return Failure{"Package entry write failed", errno};
  if(int rc = output.close()) return Failure{"Package entry close failed", rc};
  if(::fsync(parent)) return Failure{"Package entry directory sync failed", errno};
  return {};
}
Error stage(int parent, std::string name, Snapshot const& value, std::stop_token stop) {
  Descriptor folder(::openat(parent, name.c_str(), O_RDONLY | O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW));
  if(!folder.valid()) return Failure{"Package staging directory unavailable", errno};
  for(auto const& [path, bytes] : value.files) {
    if(stop.stop_requested()) return Failure{"Package installation cancelled", ECANCELED};
    if(auto failure = write_entry(folder.get(), path, bytes)) return failure;
  }
  if(int rc = folder.close()) return Failure{"Package staging directory close failed", rc};
  return {};
}
int publish(int parent, std::string temporary, std::string target, bool replace) {
#if defined(__linux__)
  return ::renameat2(parent, temporary.c_str(), parent, target.c_str(), replace ? RENAME_EXCHANGE : RENAME_NOREPLACE);
#elif defined(__APPLE__)
  return ::renameatx_np(parent, temporary.c_str(), parent, target.c_str(), replace ? RENAME_SWAP : RENAME_EXCL);
#else
  errno = ENOTSUP;
  return -1;
#endif
}
}
Result admit(std::string root, std::string path, std::stop_token stop) {
  auto result = archive_file(std::move(path), stop);
  if(std::holds_alternative<Failure>(result)) return result;
  auto& value = std::get<Snapshot>(result);
  if(root.empty() || root.front() != '/' || root.find('\0') != root.npos) return Failure{"Invalid package root", EINVAL};
  while(root.size() > 1 && root.back() == '/') root.pop_back();
  Descriptor base(::open(root.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_DIRECTORY));
  if(!base.valid()) return Failure{"Package root unavailable", errno};
  auto packages = persistence::open_child(base.get(), "packages", true);
  if(!packages.failure.ok()) return Failure{"Package directory unavailable", packages.failure.system};
  auto cache = persistence::open_child(packages.value.get(), "artifacts", true);
  if(!cache.failure.ok()) return Failure{"Package cache unavailable", cache.failure.system};
  auto parent = cache.value.get();
  struct stat info{};
  bool replace = ::fstatat(parent, value.sha256.c_str(), &info, AT_SYMLINK_NOFOLLOW) == 0;
  if(!replace && errno != ENOENT) return Failure{"Package cache stat failed", errno};
  if(replace) {
    if(!S_ISDIR(info.st_mode)) return Failure{"Invalid package cache directory", EINVAL};
    // Do not reuse a self-consistent but different manifest under this digest.
    auto prior = cached({value.target, root, root + "/packages/artifacts/" + value.sha256, value.sha256, stop});
    if(auto* existing = std::get_if<Snapshot>(&prior); existing && existing->files == value.files) return result;
    if(auto* error = std::get_if<Failure>(&prior); error && error->system != EINVAL && error->system != ENOENT && error->system != EFBIG)
      return std::move(*error);
  }
  auto token = persistence::random_hash();
  if(!token.failure.ok()) return Failure{"Package staging name unavailable", EIO};
  auto name = ".unpack-" + persistence::hex(token.value);
  if(::mkdirat(parent, name.c_str(), 0700)) return Failure{"Package cache staging failed", errno};
  auto error = stage(parent, name, value, stop);
  if(!error && stop.stop_requested()) error = Failure{"Package installation cancelled", ECANCELED};
  if(!error && publish(parent, name, value.sha256, replace)) error = Failure{"Package cache publication failed", errno};
  bool visible = !error;
  if(visible && ::fsync(parent)) error = Failure{"Package cache published but directory sync failed", errno};
  if(!visible || replace) {
    std::error_code ec;
    std::filesystem::remove_all(std::filesystem::path(root) / "packages" / "artifacts" / name, ec);
    if(ec) return Failure{(error ? error->diagnostic + "; " : "Package cache published; ") + "staging cleanup failed", ec.value()};
  }
  if(error) return std::move(*error);
  return result;
}
}
