#include "../include/pal_native/interop/posix/open/file.hpp"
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
        std::string_view key = parsed->keys[i];
        auto* value = &parsed->children[i];
        if (key == "endpoint_id") {
            if (value->kind != Kind::string)
                return {};
            route.endpoint.assign(std::exchange(value->text, {}));
            endpoint = true;
        } else if (key == "channel_kind") {
            if (value->kind != Kind::string)
                return {};
            route.channel.assign(std::exchange(value->text, {}));
            channel = true;
        } else if (key == "reply_target") {
            if (value->kind != Kind::object || value->first > value->last ||
                value->last > source.size())
                return {};
            // Only the outer DTO has a schema. Do not normalize provider keys,
            // numbers or nested values through the model's wire numeric domain.
            route.reply_target.assign(source, value->first, value->last - value->first);
        } else if (key == "control_scope_key") {
            if (value->kind != Kind::string)
                return {};
            route.scope.assign(std::exchange(value->text, {}));
        } else if (key == "correlation_id") {
            if (value->kind == Kind::string)
                route.correlation.emplace(std::exchange(value->text, {}));
            else if (value->kind != Kind::constant || value->text != "None")
                return {};
        } else
            return {};
    }
    return endpoint && channel ? std::optional<UserRoute>(transfer::move(route)) : std::nullopt;
}
std::optional<std::string> encode(UserRoute const* value) {
    if (!valid_utf8(value->endpoint) || !valid_utf8(value->channel) || !valid_utf8(value->scope) ||
        (value->correlation && !valid_utf8(*value->correlation)))
        return {};
    auto target = legacy_display::parse(value->reply_target);
    if (!target || target->kind != Kind::object)
        return {};
    // Encode only the known string fields. Preserve the exact opaque target
    // bytes, including wide integers and legacy JSON constants.
    auto out = "{\"endpoint_id\":" + Json(value->endpoint).dump() +
               ",\"channel_kind\":" + Json(value->channel).dump() +
               ",\"reply_target\":" + value->reply_target +
               ",\"control_scope_key\":" + Json(value->scope).dump() + ",\"correlation_id\":" +
               (value->correlation ? Json(*value->correlation).dump() : "null") + "}";
    return out.size() <= max_record ? std::optional<std::string>(transfer::move(out))
                                    : std::nullopt;
}
Outcome<Descriptor> route_directory(std::string root, bool write) {
    if (root.empty() || root.find('\0') != std::string::npos)
        return {{Code::invalid}};
    Descriptor parent(::pal::native_v1::posix::open_file(root.c_str(), O_RDONLY | O_DIRECTORY |
                                                                           O_CLOEXEC | O_NOFOLLOW));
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
    Descriptor input(::pal::native_v1::posix::open_at(
        directory.value.get(), name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    if (!input.valid())
        return errno == ENOENT ? UserRouteReceipt{} : UserRouteReceipt{io_failure()};
    auto before = fingerprint(input.get(), 1);
    if (!before.failure.ok())
        return {before.failure};
    if (before.value.size > max_record)
        return {{Code::overflow}};
    std::string source(static_cast<std::size_t>(before.value.size), '\0');
    if (!read_bytes(input.get(), std::as_writable_bytes(std::span(source))))
        return {io_failure()};
    auto after = fingerprint(input.get(), before.value.size);
    if (!after.failure.ok())
        return {after.failure};
    if (after.value != before.value)
        return {{Code::stale}};
    if (auto error = input.close())
        return {io_failure(error)};
    auto decoded = decode(transfer::move(source));
    if (!decoded)
        return {{Code::invalid}};
    current_.emplace(*transfer::move(decoded));
    return {{}, current_};
}

UserRouteReceipt UserRouteOwner::save(UserRoute value) {
    using namespace persistence;
    if (!on_owner())
        return {{Code::unavailable}};
    auto document = encode(&value);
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
    Descriptor output(::pal::native_v1::posix::open_at(
        dir, temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
    if (!output.valid())
        return {io_failure()};
    std::optional<Failure> failure;
    if (!write_text(output.get(), *document, 0) || ::fsync(output.get()) != 0)
        failure.emplace(io_failure());
    if (auto error = output.close(); error && !failure)
        failure.emplace(io_failure(error));
    if (!failure && ::renameat(dir, temporary.c_str(), dir, name) != 0)
        failure.emplace(io_failure());
    if (failure) {
        if (::unlinkat(dir, temporary.c_str(), 0) != 0 && errno != ENOENT)
            failure->cleanup = errno;
        return {*failure};
    }
    // A rename succeeded: the visible snapshot is new even if directory
    // durability is subsequently refused. Do not claim an implicit rollback.
    current_.emplace(transfer::move(value));
    if (::fsync(dir) != 0)
        return {{Code::io, errno, Extent::committed}};
    return {{Code::ok, 0, Extent::committed}};
}
}
