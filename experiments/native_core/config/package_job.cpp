#include "package_job.hpp"
#include "../persistence/io.hpp"
#include <uv.h>

namespace pal::native_v1::config::packages::job {
using persistence::Descriptor;

Stored persist(std::string root, Write request) {
  auto fail = [&](std::string diagnostic, int system, Publication publication = Publication::absent) {
    return Stored{request.id, request.revision, publication, Failure{std::move(diagnostic), system}};
  };
  if(root.empty() || root.find('\0') != std::string::npos || !job_id(request.id) || !request.revision || request.content.empty() ||
     request.content.size() > 1024 * 1024 || request.previous.size() > 1024 * 1024 || ((request.revision == 1) != request.previous.empty()))
    return fail("invalid job write", EINVAL);
  auto parsed = ir::parse_json(request.content);
  auto* object = std::get_if<Json>(&parsed);
  if(!object || !object->is_object() || !object->contains("job_id") || (*object)["job_id"] != request.id || !object->contains("status") ||
     !(*object)["status"].is_string() || ir::validate_wire_json(*object))
    return fail("invalid job record", EINVAL);
  Descriptor base(::open(root.c_str(), O_DIRECTORY | O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
  if(!base.valid()) return fail("package root unavailable", errno);
  auto packages = persistence::open_child(base.get(), "packages", true);
  if(!packages.failure.ok()) return fail("package directory unavailable", packages.failure.system);
  auto jobs = persistence::open_child(packages.value.get(), "jobs", true);
  if(!jobs.failure.ok()) return fail("package job directory unavailable", jobs.failure.system);
  auto dir = jobs.value.get();
  // The runtime owns the only producer. Compare the exact committed
  // predecessor under the directory fence to reject stale work on disk.
  if(::flock(dir, LOCK_EX | LOCK_NB)) return fail("package job directory busy", errno);
  auto name = request.id + ".json";
  if(!request.previous.empty()) {
    Descriptor prior(::openat(dir, name.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    if(!prior.valid()) return fail("job predecessor unavailable", errno);
    struct stat info{};
    if(::fstat(prior.get(), &info)) return fail("job predecessor stat failed", errno);
    if(!S_ISREG(info.st_mode) || info.st_size != static_cast<off_t>(request.previous.size())) return fail("job predecessor changed", ESTALE);
    std::string bytes(request.previous.size(), '\0');
    if(!persistence::read_all(prior.get(), {reinterpret_cast<unsigned char*>(bytes.data()), bytes.size()})) return fail("job predecessor read failed", errno);
    if(int rc = prior.close()) return fail("job predecessor close failed", rc);
    if(bytes != request.previous) return fail("job predecessor changed", ESTALE);
  }
  unsigned char random[16];
  if(int rc = uv_random(nullptr, nullptr, random, sizeof random, 0, nullptr)) return fail("job temporary name unavailable", rc);
  std::string temp = ".pending-";
  constexpr std::string_view digits = "0123456789abcdef";
  for(auto byte : random) {
    temp += digits[byte >> 4];
    temp += digits[byte & 15];
  }
  Descriptor output(::openat(dir, temp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
  if(!output.valid()) return fail("job stage open failed", errno);
  int error = 0;
  if(!persistence::write_all(output.get(), {reinterpret_cast<unsigned char const*>(request.content.data()), request.content.size()}, 0) ||
     ::fsync(output.get()))
    error = errno;
  if(int rc = output.close(); rc && !error) error = rc;
  bool initial = request.previous.empty();
  if(!error && (initial ? ::linkat(dir, temp.c_str(), dir, name.c_str(), 0) : ::renameat(dir, temp.c_str(), dir, name.c_str()))) error = errno;
  if((error || initial) && ::unlinkat(dir, temp.c_str(), 0))
    return fail("job stage cleanup failed", errno, error ? Publication::absent : Publication::uncertain);
  if(error) return fail("job publication failed", error);
  if(::fsync(dir)) return fail("job directory sync failed", errno, Publication::uncertain);
  if(int rc = jobs.value.close()) return fail("job directory close failed", rc, Publication::uncertain);
  return {std::move(request.id), request.revision, Publication::durable};
}
}
