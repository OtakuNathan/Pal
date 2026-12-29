#pragma once
#include "profile_codec.hpp"
#include "repository.hpp"
#include <type_traits>

namespace pal::native_v1::identity {
struct RefreshIdentity {};
struct ReadProjection {};
struct RefreshPrompt {};
using ServiceCommand = std::variant<RefreshIdentity, ReadProjection, EnsureDefaults, UpdateTimezone,
                                    PromptSelection, RefreshPrompt>;
struct ServiceReply {
    StorageReply storage;
    Snapshot snapshot{};
    PromptText prompt{};
};
class ResidentIdentityOwner {
    Repository repository_;
    ProjectionOwner projection_;
    ServiceReply refresh() {
        return refresh({});
    }
    ServiceReply refresh(StorageReply prior);

  public:
    StorageReply configure(std::string path) {
        return configure(transfer::move(path), Access::read_write);
    }
    [[nodiscard]] StorageReply configure(std::string path, Access access);
    ServiceReply apply(ServiceCommand command);
    [[nodiscard]] ArchiveTimezoneRead archive_timezone() {
        return repository_.read_archive_timezone();
    }
};
}
