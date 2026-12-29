#include "../include/pal_native/interop/posix/open/flags.hpp"
#include "../include/pal_native/interop/posix/open/file.hpp"
#include "../include/pal_native/json_write.hpp"
#include "pal_native/interop/posix/unix_address.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "configuration_client.hpp"
#include "identity_inspect.hpp"
#include "runtime_root_lease.hpp"
#include "../model/cache_configuration.hpp"
#include <charconv>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <limits>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>

namespace pal::native_v1::bootstrap {
namespace {
using persistence::Descriptor;
using Json = persistence::Json;
using Bytes = persistence::Bytes;
using Clock = std::chrono::steady_clock;
constexpr std::size_t max_frame = 16 * 1024 * 1024;

enum class Extent { not_submitted, unknown };
struct Failure {
    std::string_view stage;
    int system = 0;
    Extent extent = Extent::not_submitted;
    int cleanup = 0;
};
struct Response {
    Json body;
    int cleanup = 0;
};
using Reply = std::variant<Failure, Response>;

int emit(std::string value, FILE* stream, int code) {
    value += '\n';
    if (std::fwrite(value.data(), 1, value.size(), stream) != value.size() ||
        std::fflush(stream) == EOF)
        return 2;
    return code;
}
int error(Json value, bool json) {
    return emit(value.dump(), json ? stdout : stderr, 2);
}
int error(Failure failure, bool json) {
    Json value{{"status", "error"},
               {"error", "Local configuration request failed"},
               {"stage", failure.stage},
               {"system", failure.system},
               {"cleanup", failure.cleanup},
               {"outcome", failure.extent == Extent::not_submitted ? "not_submitted" : "unknown"}};
    if (failure.extent == Extent::unknown)
        wire_json::put(&value, "recovery",
                       "Inspect owner state before retrying; no storage fallback was attempted.");
    return error(transfer::move(value), json);
}
int identity_error(identity::StorageReply value, bool json) {
    return error(Json{{"status", "error"},
                      {"source", "persisted"},
                      {"error", "identity inspection refused"},
                      {"storage_code", static_cast<int>(value.code)},
                      {"sqlite_code", value.sqlite_code},
                      {"cleanup_code", value.cleanup_code},
                      {"extent", static_cast<int>(value.extent)}},
                 json);
}
bool owned_directory(int fd, mode_t forbidden) noexcept {
    struct stat info{};
    return ::fstat(fd, &info) == 0 && S_ISDIR(info.st_mode) && info.st_uid == ::geteuid() &&
           !(info.st_mode & forbidden);
}
bool socket_identity(int fd, struct stat* info) noexcept {
    return ::fstatat(fd, "config.sock", info, AT_SYMLINK_NOFOLLOW) == 0 &&
           S_ISSOCK(info->st_mode) && info->st_uid == ::geteuid() && !(info->st_mode & 0077);
}
bool same_peer(int fd) noexcept {
#if defined(__linux__)
    struct ucred peer{};
    socklen_t size = sizeof(peer);
    return ::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &size) == 0 && size == sizeof(peer) &&
           peer.uid == ::geteuid();
#elif defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
    uid_t uid{};
    gid_t gid{};
    return ::getpeereid(fd, &uid, &gid) == 0 && uid == ::geteuid();
#else
    return false;
#endif
}
int wait_io(int fd, short event, Clock::time_point deadline) noexcept {
    pollfd item{fd, event, 0};
    for (;;) {
        auto remaining =
            std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now()).count();
        if (remaining <= 0)
            return ETIMEDOUT;
        auto count = ::poll(
            &item, 1,
            static_cast<int>(std::min<std::int64_t>(remaining, std::numeric_limits<int>::max())));
        if (count > 0)
            return item.revents & POLLNVAL ? EBADF : 0;
        if (count == 0)
            continue;
        if (errno != EINTR)
            return errno;
    }
}
int connect_local(int fd, sockaddr_un address, Clock::time_point deadline) noexcept {
    if (interop::connect_unix(fd, &address) == 0)
        return 0;
    auto code = errno;
    if (code != EINPROGRESS && code != EINTR)
        return code;
    if (auto failed = wait_io(fd, POLLOUT, deadline))
        return failed;
    socklen_t size = sizeof(code);
    if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &code, &size))
        return errno;
    return code;
}
struct Send {
    int system;
    std::size_t bytes;
};
Send send_frame(int fd, Bytes bytes, Clock::time_point deadline) noexcept {
    constexpr int flags =
#ifdef MSG_NOSIGNAL
        MSG_NOSIGNAL;
#else
        0;
#endif
    std::size_t sent = 0;
    while (sent < bytes.size()) {
        if (auto failed = wait_io(fd, POLLOUT, deadline))
            return {failed, sent};
        auto count = ::send(fd, bytes.data() + sent, bytes.size() - sent, flags);
        if (count > 0)
            sent += static_cast<std::size_t>(count);
        else if (count == 0)
            return {EPIPE, sent};
        else if (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK)
            return {errno, sent};
    }
    return {0, sent};
}

struct Read {
    int system = 0;
    Bytes bytes;
};
Read read_exact(int fd, std::size_t size, Clock::time_point deadline) {
    Bytes bytes(size);
    for (std::size_t at = 0; at < size;) {
        if (auto failed = wait_io(fd, POLLIN, deadline))
            return {failed, {}};
        auto count = ::recv(fd, bytes.data() + at, size - at, 0);
        if (count > 0)
            at += static_cast<std::size_t>(count);
        else if (count == 0)
            return {ECONNRESET, {}};
        else if (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK)
            return {errno, {}};
    }
    return {0, transfer::move(bytes)};
}
// This one-shot external CLI never submits a second request or falls back
// to a database after attempting a resident request. The request method is
// a closed enum; cache parameters are built only from a typed patch.
Reply exchange(std::string root, ConfigurationQuery query, std::uint32_t timeout_ms, Json params) {
    auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
    Descriptor base(::pal::native_v1::posix::open_file(root.c_str(), O_RDONLY | O_DIRECTORY |
                                                                         O_CLOEXEC | O_NOFOLLOW));
    if (!base.valid() || !owned_directory(base.get(), 0077))
        return Failure{"private_root", EACCES};
    auto data = persistence::open_child(base.get(), "data", false);
    if (!data.failure.ok() || !data.value.valid() || !owned_directory(data.value.get(), 0))
        return Failure{"configuration_directory", EACCES};
    auto control = persistence::open_child(data.value.get(), "control", false);
    if (!control.failure.ok() || !control.value.valid() || !owned_directory(control.value.get(), 0))
        return Failure{"configuration_directory", EACCES};
    struct stat before{};
    if (!socket_identity(control.value.get(), &before))
        return Failure{"configuration_socket", EACCES};
    auto path = root + "/data/control/config.sock";
    sockaddr_un address{};
    if (path.size() >= sizeof(address.sun_path))
        return Failure{"configuration_socket", ENAMETOOLONG};
    address.sun_family = AF_UNIX;
    std::copy(path.begin(), path.end(), address.sun_path);
    struct Connection {
        Descriptor fd;
        Reply finish(Reply result) noexcept {
            auto cleanup = fd.close();
            if (auto* failure = std::get_if<Failure>(&result))
                failure->cleanup = cleanup;
            else
                std::get<Response>(result).cleanup = cleanup;
            return result;
        }
    };
    Connection connection{Descriptor(::socket(AF_UNIX, SOCK_STREAM, 0))};
    if (!connection.fd.valid())
        return Failure{"socket", errno};
    auto flags = posix::file_flags(connection.fd.get());
    if (flags < 0 || !posix::set_flags(connection.fd.get(), flags | O_NONBLOCK) ||
        !posix::close_on_exec(connection.fd.get()))
        return connection.finish(Failure{"socket_setup", errno});
#ifdef SO_NOSIGPIPE
    int enabled = 1;
    if (::setsockopt(connection.fd.get(), SOL_SOCKET, SO_NOSIGPIPE, &enabled, sizeof(enabled)))
        return connection.finish(Failure{"socket_setup", errno});
#endif
    if (auto failed = connect_local(connection.fd.get(), address, deadline))
        return connection.finish(Failure{"connect", failed});
    struct stat after{};
    if (!same_peer(connection.fd.get()) || !socket_identity(control.value.get(), &after) ||
        before.st_dev != after.st_dev || before.st_ino != after.st_ino)
        return connection.finish(Failure{"peer_identity", EACCES});
    auto id = "pal-native-config-" + std::to_string(::getpid());
    auto encoded = persistence::encode_value(Json{{"type", "request"},
                                                  {"id", id},
                                                  {"method", configuration_method(query)},
                                                  {"params", transfer::move(params)}});
    if (!encoded.failure.ok() || encoded.value.empty() || encoded.value.size() > max_frame)
        return connection.finish(Failure{"request_encoding", EINVAL});
    auto size = encoded.value.size();
    Bytes wire;
    wire.reserve(size + 4);
    for (int shift = 24; shift >= 0; shift -= 8)
        wire.push_back(static_cast<std::uint8_t>(size >> shift));
    wire.insert(wire.end(), encoded.value.begin(), encoded.value.end());
    auto sent = send_frame(connection.fd.get(), transfer::move(wire), deadline);
    if (sent.system)
        return connection.finish(
            Failure{"send", sent.system, sent.bytes ? Extent::unknown : Extent::not_submitted});
    auto header = read_exact(connection.fd.get(), 4, deadline);
    if (header.system)
        return connection.finish(Failure{"reply_header", header.system, Extent::unknown});
    size = 0;
    for (auto byte : header.bytes)
        size = (size << 8) | byte;
    if (!size || size > max_frame)
        return connection.finish(Failure{"reply_size", EINVAL, Extent::unknown});
    auto body = read_exact(connection.fd.get(), size, deadline);
    if (body.system)
        return connection.finish(Failure{"reply_body", body.system, Extent::unknown});
    auto decoded = persistence::decode_value(transfer::move(body).bytes);
    if (!decoded.failure.ok() || !decoded.value.is_object())
        return connection.finish(Failure{"reply_decode", EINVAL, Extent::unknown});
    auto* object = &decoded.value;
    auto type = object->find("type"), correlation = object->find("id"), ok = object->find("ok");
    if (object->size() != 4 || type == object->end() || *type != "response" ||
        correlation == object->end() || *correlation != id || ok == object->end() ||
        !ok->is_boolean())
        return connection.finish(Failure{"reply_correlation", EINVAL, Extent::unknown});
    auto payload = object->find(*ok == true ? "result" : "error");
    if (payload == object->end() || !payload->is_object())
        return connection.finish(Failure{"reply_payload", EINVAL, Extent::unknown});
    if (*ok == false) {
        auto message = payload->find("message");
        if (message == payload->end() || !message->is_string())
            return connection.finish(Failure{"reply_payload", EINVAL, Extent::unknown});
    }
    return connection.finish(Response{transfer::move(decoded).value});
}
int render_exchange(Reply result, bool json, bool domain_exit) {
    if (std::holds_alternative<Failure>(result))
        return error(std::get<Failure>(transfer::move(result)), json);
    auto response = std::get<Response>(transfer::move(result));
    bool ok = response.body.at("ok") == true;
    if (response.cleanup)
        return error(Json{{"status", "error"},
                          {"error", "Configuration socket release failed"},
                          {"cleanup", response.cleanup},
                          {"owner_response", std::exchange(response.body, {})}},
                     json);
    if (ok) {
        auto const* result = &response.body.at("result");
        return emit(result->dump(2), stdout,
                    domain_exit && (!result->is_object() || !result->contains("status") ||
                                    (*result)["status"] != "ok")
                        ? 2
                        : 0);
    }
    auto owner_error = std::exchange(response.body.at("error"), Json{});
    return error(Json{{"status", "error"},
                      {"error", owner_error.at("message")},
                      {"owner_error", transfer::move(owner_error)}},
                 json);
}
}
int configuration_cli(std::string root, ConfigurationQuery query, bool json,
                      std::uint32_t timeout_ms) {
    std::error_code ec;
    auto directory = std::filesystem::canonical(transfer::move(root), ec);
    auto database = directory / "pal.sqlite3";
    if (ec || !std::filesystem::is_regular_file(database, ec) || ec) {
        if (query == ConfigurationQuery::identity_inspect)
            return identity_error({identity::StorageCode::unavailable}, json);
        return error(Failure{"runtime_database", ec.value()}, json);
    }
    auto acquired = RuntimeRootLease::acquire(directory.string());
    if (auto* lease = std::get_if<RuntimeRootLease>(&acquired)) {
        if (query != ConfigurationQuery::identity_inspect) {
            auto cleanup = lease->close();
            return error(
                Json{
                    {"status", "error"},
                    {"error",
                     query == ConfigurationQuery::identity_refresh
                         ? "Identity refresh requires a running Pal; a new host loads identity on start."
                     : query == ConfigurationQuery::plugins_inspect
                         ? "Plugin inspection requires a running installed Native resident; use check-plugin-roster offline."
                         : "Control status requires a running Pal."},
                    {"outcome", "not_submitted"},
                    {"package_cleanup", cleanup.package},
                    {"root_cleanup", cleanup.root}},
                json);
        }
        auto inspected = inspect_identity(database.string());
        auto cleanup = lease->close();
        if (!cleanup.ok())
            return error(Json{{"status", "error"},
                              {"error", "Offline identity lease release failed"},
                              {"package_cleanup", cleanup.package},
                              {"root_cleanup", cleanup.root}},
                         json);
        if (std::holds_alternative<identity::StorageReply>(inspected))
            return identity_error(std::get<identity::StorageReply>(transfer::move(inspected)),
                                  json);
        return emit(std::get<std::string>(transfer::move(inspected)), stdout, 0);
    }
    auto fault = std::get<RuntimeLeaseFailure>(transfer::move(acquired));
    if (!fault.cleanup.ok() || fault.directory_cleanup ||
        (fault.code != RuntimeLeaseCode::native_busy &&
         fault.code != RuntimeLeaseCode::legacy_busy))
        return error(Json{{"status", "error"},
                          {"error", "Runtime lease inspection failed"},
                          {"code", static_cast<int>(fault.code)},
                          {"system", fault.system},
                          {"directory_cleanup", fault.directory_cleanup},
                          {"package_cleanup", fault.cleanup.package},
                          {"root_cleanup", fault.cleanup.root},
                          {"outcome", "not_submitted"}},
                     json);
    return render_exchange(exchange(directory.string(), query, timeout_ms, Json::object()), json,
                           false);
}
int configuration_memory_live(std::string root, bool providers, std::optional<std::string> provider,
                              bool json, std::uint32_t timeout_ms) {
    Json params = Json::object();
    if (provider)
        wire_json::put(&params, "name", *transfer::move(provider));
    return render_exchange(exchange(transfer::move(root),
                                    providers ? ConfigurationQuery::memory_providers
                                              : ConfigurationQuery::memory_inspect,
                                    timeout_ms, transfer::move(params)),
                           json, false);
}
int configuration_memory_provider_lifecycle_live(std::string root, ProviderLifecycleRequest request,
                                                 bool json, std::uint32_t timeout_ms) {
    std::error_code ec;
    auto directory = std::filesystem::canonical(transfer::move(root), ec);
    if (ec || !std::filesystem::is_directory(directory, ec))
        return error(Json{{"status", "error"},
                          {"error", "Runtime root unavailable"},
                          {"outcome", "not_submitted"}},
                     json);
    auto method = provider_method(request.action);
    return render_exchange(exchange(directory.string(), method, timeout_ms,
                                    Json{{"name", transfer::move(request).provider}}),
                           json, true);
}
int configuration_memory_swap_status_live(std::string root,
                                          memory::l3_inventory::SwapStatusQuery query, bool json,
                                          std::uint32_t timeout_ms) {
    std::error_code ec;
    auto directory = std::filesystem::canonical(transfer::move(root), ec);
    if (ec || !std::filesystem::is_directory(directory, ec))
        return error(Json{{"status", "error"},
                          {"error", "Runtime root unavailable"},
                          {"outcome", "not_submitted"}},
                     json);
    auto method = swap_method(query.action);
    Json params = query.action == memory::l3_inventory::SwapControl::start
                      ? Json{{"name", std::exchange(query.provider, {})}}
                      : Json{{"job_id", transfer::move(query).job_id}};
    return render_exchange(exchange(directory.string(), method, timeout_ms, transfer::move(params)),
                           json, true);
}
int configuration_memory_refresh_live(std::string root, memory::index_refresh::Request request,
                                      bool json, std::uint32_t timeout_ms) {
    std::error_code ec;
    auto directory = std::filesystem::canonical(transfer::move(root), ec);
    if (ec || !std::filesystem::is_directory(directory, ec))
        return error(Json{{"status", "error"},
                          {"error", "Runtime root unavailable"},
                          {"outcome", "not_submitted"}},
                     json);
    Json params{{"limit", request.limit}, {"retry_failed", request.retry_failed}};
    if (request.provider)
        wire_json::put(&params, "name", std::exchange(*request.provider, {}));
    return render_exchange(exchange(directory.string(), ConfigurationQuery::memory_refresh,
                                    timeout_ms, transfer::move(params)),
                           json, true);
}
int configuration_cache_live(std::string root, model::cache_configuration::Patch patch, bool json,
                             std::uint32_t timeout_ms) {
    namespace c = model::cache_configuration;
    auto query =
        patch.empty() ? ConfigurationQuery::cache_inspect : ConfigurationQuery::cache_configure;
    Json params = Json::object();
    if (patch.mode)
        wire_json::put(&params, "mode",
                       *patch.mode == c::Mode::keep_alive ? "keep-alive" : "reminder");
    if (patch.enabled)
        wire_json::put(&params, "enabled", *patch.enabled);
    auto append = [out = &params](std::optional<std::string> value, char const* key) {
        if (!value)
            return true;
        auto digits = c::decimal(*transfer::move(value));
        if (!digits)
            return false;
        std::uint64_t result{};
        auto parsed = std::from_chars(digits->data(), digits->data() + digits->size(), result);
        if (parsed.ec != std::errc{} || parsed.ptr != digits->data() + digits->size())
            return false;
        wire_json::put(out, key, result);
        return true;
    };
    if (!append(std::exchange(patch.lead_seconds, {}), "lead_seconds") ||
        !append(std::exchange(patch.min_prefix_tokens, {}), "min_prefix_tokens"))
        return error(Failure{"cache_presentation_range", EINVAL}, json);
    return render_exchange(
        exchange(transfer::move(root), query, timeout_ms, transfer::move(params)), json, false);
}
}
