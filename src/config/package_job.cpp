#include "../include/pal_native/interop/posix/open/file.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "package_storage.hpp"
#include "package_job.hpp"
#include "../persistence/io.hpp"
#include <uv.h>

namespace pal::native_v1::config::packages::job {
using persistence::Descriptor;

Stored persist(std::string root, Write request) {
    if (root.empty() || root.find('\0') != std::string::npos || !job_id(request.id) ||
        !request.revision || request.content.empty() || request.content.size() > 1024 * 1024 ||
        request.previous.size() > 1024 * 1024 ||
        ((request.revision == 1) != request.previous.empty()))
        return request.failed("invalid job write", EINVAL);
    auto parsed = ir::parse_json(request.content);
    auto* object = std::get_if<Json>(&parsed);
    if (!object || !object->is_object() || !object->contains("job_id") ||
        (*object)["job_id"] != request.id || !object->contains("status") ||
        !(*object)["status"].is_string() || ir::validate_wire_json(&*object))
        return request.failed("invalid job record", EINVAL);
    Descriptor base(::pal::native_v1::posix::open_file(root.c_str(), O_DIRECTORY | O_RDONLY |
                                                                         O_CLOEXEC | O_NOFOLLOW));
    if (!base.valid())
        return request.failed("package root unavailable", errno);
    auto packages = persistence::open_child(base.get(), "packages", true);
    if (!packages.failure.ok())
        return request.failed("package directory unavailable", packages.failure.system);
    auto jobs = persistence::open_child(packages.value.get(), "jobs", true);
    if (!jobs.failure.ok())
        return request.failed("package job directory unavailable", jobs.failure.system);
    auto dir = jobs.value.get();
    // The runtime owns the only producer. Compare the exact committed
    // predecessor under the directory fence to reject stale work on disk.
    if (::flock(dir, LOCK_EX | LOCK_NB))
        return request.failed("package job directory busy", errno);
    auto name = request.id + ".json";
    if (!request.previous.empty()) {
        Descriptor prior(::pal::native_v1::posix::open_at(
            dir, name.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
        if (!prior.valid())
            return request.failed("job predecessor unavailable", errno);
        struct stat info{};
        if (::fstat(prior.get(), &info))
            return request.failed("job predecessor stat failed", errno);
        if (!S_ISREG(info.st_mode) || info.st_size != static_cast<off_t>(request.previous.size()))
            return request.failed("job predecessor changed", ESTALE);
        std::string bytes(request.previous.size(), '\0');
        if (!persistence::read_bytes(prior.get(), std::as_writable_bytes(std::span(bytes))))
            return request.failed("job predecessor read failed", errno);
        if (int rc = prior.close())
            return request.failed("job predecessor close failed", rc);
        if (bytes != request.previous)
            return request.failed("job predecessor changed", ESTALE);
    }
    if (auto error =
            storage::publish(dir, transfer::move(name), request.content, request.previous.empty()))
        return request.failed(std::exchange(error->failure.diagnostic, {}), error->failure.system,
                              error->visible ? Publication::uncertain : Publication::absent);
    if (int rc = jobs.value.close())
        return request.failed("job directory close failed", rc, Publication::uncertain);
    return {std::exchange(request.id, {}), request.revision, Publication::durable};
}
}

namespace pal::native_v1::config::packages::storage {
std::optional<PublicationError> publish(int dir, std::string name, std::string_view content,
                                        bool initial) {
    using persistence::Descriptor;
    auto fail = [](std::string diagnostic, int code, bool visible) {
        return PublicationError{Failure{transfer::move(diagnostic), code}, visible};
    };
    if (name.find('/') != name.npos || name.find('\0') != name.npos || !name.ends_with(".json") ||
        content.empty() || content.size() > 1024 * 1024)
        return fail("invalid package record", EINVAL, false);
    unsigned char random[16];
    if (int rc = uv_random(nullptr, nullptr, random, sizeof random, 0, nullptr))
        return fail("package temporary name unavailable", rc, false);
    std::string temp = ".pending-";
    constexpr std::string_view digits = "0123456789abcdef";
    for (auto byte : random) {
        temp += digits[byte >> 4];
        temp += digits[byte & 15];
    }
    Descriptor output(::pal::native_v1::posix::open_at(
        dir, temp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
    if (!output.valid())
        return fail("package stage open failed", errno, false);
    int error = 0;
    if (!persistence::write_text(output.get(), content, 0) || ::fsync(output.get()))
        error = errno;
    if (int rc = output.close(); rc && !error)
        error = rc;

    if (!error && (initial ? ::linkat(dir, temp.c_str(), dir, name.c_str(), 0)
                           : ::renameat(dir, temp.c_str(), dir, name.c_str())))
        error = errno;
    if ((error || initial) && ::unlinkat(dir, temp.c_str(), 0))
        return fail("package stage cleanup failed", errno, !error);
    if (error)
        return fail("package publication failed", error, false);
    if (::fsync(dir))
        return fail("package directory sync failed", errno, true);

    return {};
}
}
