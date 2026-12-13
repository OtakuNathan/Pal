#include "service.hpp"
#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) && (defined(__EXCEPTIONS) || defined(_CPPUNWIND))
#error Resident identity owner must compile without exceptions
#endif
namespace pal::native_v1::identity {
StorageReply ResidentIdentityOwner::configure(std::string path, Access access) {
    return repository_.configure(std::move(path), access);
}
ServiceReply ResidentIdentityOwner::refresh(StorageReply prior) {
    if (!prior)
        return {std::move(prior)};
    auto read = repository_.read();
    if (!read) {
        if (prior.extent == StorageExtent::committed)
            read.extent = StorageExtent::committed;
        return {std::move(read)};
    }
    auto snapshot = decode_profiles(std::move(read.rows));
    if (!snapshot || projection_.publish(std::move(*snapshot)) != PublishCode::ok) {
        prior.code = StorageCode::invalid;
        return {std::move(prior)};
    }
    return {std::move(prior), projection_.read()};
}
ServiceReply ResidentIdentityOwner::apply(ServiceCommand command) {
    return std::visit(
        [this](auto value) -> ServiceReply {
            using T = decltype(value);
            if constexpr (std::is_same_v<T, RefreshIdentity>)
                return refresh();
            else if constexpr (std::is_same_v<T, RefreshPrompt>) {
                // Capture the detached prompt from exactly the projection just
                // published by this read. No intervening inspection or refresh.
                auto result = refresh();
                if (result.storage && result.snapshot.persona)
                    result.prompt = projection_.prompt({"", true});
                return result;
            } else if constexpr (std::is_same_v<T, EnsureDefaults>)
                return refresh(repository_.defaults(std::move(value)));
            else if constexpr (std::is_same_v<T, UpdateTimezone>) {
                auto result = refresh(repository_.timezone(std::move(value)));
                if (result.storage && !result.snapshot.preferences)
                    result.storage.code = StorageCode::invalid;
                return result;
            } else {
                if (!projection_.ready()) {
                    auto result = refresh();
                    if (!result.storage)
                        return result;
                }
                if constexpr (std::is_same_v<T, ReadProjection>)
                    return {{}, projection_.read()};
                else
                    return {{}, {}, projection_.prompt(std::move(value))};
            }
        },
        std::move(command));
}
}
