#include "user_route.hpp"
#include "../persistence/io.hpp"
#include "../persistence/legacy_display.hpp"

#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) && (defined(__EXCEPTIONS) || defined(_CPPUNWIND))
#error Native user route owner must compile without exceptions
#endif

namespace pal::native_v1::channel {
namespace {
using namespace persistence;
using legacy_display::Kind;
constexpr char name[] = "last_user_route.json";

std::optional<UserRoute> decode(std::string source) {
    auto parsed = legacy_display::parse(source);
    if (!parsed || parsed->kind != Kind::object || parsed->keys.size() != parsed->children.size())
        return {};
    UserRoute route;
    bool endpoint = false, channel = false;
    for (std::size_t i = 0; i < parsed->keys.size(); ++i) {
        auto& key = parsed->keys[i];
        auto& value = parsed->children[i];
        if (key == "endpoint_id") {
            if (value.kind != Kind::string)
                return {};
            route.endpoint = std::move(value.text);
            endpoint = true;
        } else if (key == "channel_kind") {
            if (value.kind != Kind::string)
                return {};
            route.channel = std::move(value.text);
            channel = true;
        } else if (key == "reply_target") {
            if (value.kind != Kind::object || value.first > value.last ||
                value.last > source.size())
                return {};
            // Only the outer DTO has a schema. Do not normalize provider keys,
            // numbers or nested values through the model's wire numeric domain.
            route.reply_target = source.substr(value.first, value.last - value.first);
        } else if (key == "control_scope_key") {
            if (value.kind != Kind::string)
                return {};
            route.scope = std::move(value.text);
        } else if (key == "correlation_id") {
            if (value.kind == Kind::string)
                route.correlation = std::move(value.text);
            else if (value.kind != Kind::constant || value.text != "None")
                return {};
        } else
            return {};
    }
    return endpoint && channel ? std::optional<UserRoute>(std::move(route)) : std::nullopt;
}
std::optional<std::string> encode(UserRoute value) {
    if (!valid_utf8(value.endpoint) || !valid_utf8(value.channel) || !valid_utf8(value.scope) ||
        (value.correlation && !valid_utf8(*value.correlation)))
        return {};
    auto target = legacy_display::parse(value.reply_target);
    if (!target || target->kind != Kind::object)
        return {};
    // Encode only the known string fields. Preserve the exact opaque target
    // bytes, including wide integers and legacy JSON constants.
    auto out = "{\"endpoint_id\":" + Json(std::move(value.endpoint)).dump() +
               ",\"channel_kind\":" + Json(std::move(value.channel)).dump() +
               ",\"reply_target\":" + std::move(value.reply_target) +
               ",\"control_scope_key\":" + Json(std::move(value.scope)).dump() +
               ",\"correlation_id\":" +
               (value.correlation ? Json(std::move(*value.correlation)).dump() : "null") + "}";
    return out.size() <= max_record ? std::optional<std::string>(std::move(out)) : std::nullopt;
}
Outcome<Descriptor> route_directory(std::string root, bool write) {
    if (root.empty() || root.find('\0') != std::string::npos)
        return {{Code::invalid}};
    Descriptor parent(::open(root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (!parent.valid())
        return errno == ENOENT && !write ? Outcome<Descriptor>{}
                                         : Outcome<Descriptor>{io_failure()};
    return open_child(parent.get(), "channel", write);
}
}

UserRouteReceipt UserRouteOwner::read() {
    using namespace persistence;
    if (!on_owner())
        return {{Code::unavailable}};
    if (current_)
        return {{}, current_};
    auto directory = route_directory(root_, false);
    if (!directory.failure.ok() || !directory.value.valid())
        return {directory.failure};
    Descriptor input(
        ::openat(directory.value.get(), name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    if (!input.valid())
        return errno == ENOENT ? UserRouteReceipt{} : UserRouteReceipt{io_failure()};
    auto before = fingerprint(input.get(), 1);
    if (!before.failure.ok())
        return {before.failure};
    if (before.value.size > max_record)
        return {{Code::overflow}};
    std::string source(static_cast<std::size_t>(before.value.size), '\0');
    if (!read_all(input.get(), {reinterpret_cast<unsigned char*>(source.data()), source.size()}))
        return {io_failure()};
    auto after = fingerprint(input.get(), before.value.size);
    if (!after.failure.ok())
        return {after.failure};
    if (after.value != before.value)
        return {{Code::stale}};
    if (auto error = input.close())
        return {io_failure(error)};
    auto decoded = decode(std::move(source));
    if (!decoded)
        return {{Code::invalid}};
    current_ = std::move(decoded);
    return {{}, current_};
}

UserRouteReceipt UserRouteOwner::save(UserRoute value) {
    using namespace persistence;
    if (!on_owner())
        return {{Code::unavailable}};
    auto document = encode(value);
    if (!document)
        return {{Code::invalid}};
    auto directory = route_directory(root_, true);
    if (!directory.failure.ok() || !directory.value.valid())
        return {directory.failure.ok() ? Failure{Code::unavailable} : directory.failure};
    auto entropy = random_hash();
    if (!entropy.failure.ok())
        return {entropy.failure};
    auto temporary = ".last_user_route." + hex(entropy.value) + ".tmp";
    auto dir = directory.value.get();
    Descriptor output(::openat(dir, temporary.c_str(),
                               O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
    if (!output.valid())
        return {io_failure()};
    Failure failure;
    if (!write_all(output.get(),
                   {reinterpret_cast<unsigned char const*>(document->data()), document->size()},
                   0) ||
        ::fsync(output.get()) != 0)
        failure = io_failure();
    if (auto error = output.close(); error && failure.ok())
        failure = io_failure(error);
    if (failure.ok() && ::renameat(dir, temporary.c_str(), dir, name) != 0)
        failure = io_failure();
    if (!failure.ok()) {
        if (::unlinkat(dir, temporary.c_str(), 0) != 0 && errno != ENOENT)
            failure.cleanup = errno;
        return {failure};
    }
    // A rename succeeded: the visible snapshot is new even if directory
    // durability is subsequently refused. Do not claim an implicit rollback.
    current_.emplace(std::move(value));
    if (::fsync(dir) != 0)
        return {{Code::io, errno, Extent::committed}};
    return {{Code::ok, 0, Extent::committed}};
}
}
