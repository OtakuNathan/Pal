#include "identity_inspect.hpp"
#include "../identity/snapshot_json.hpp"

namespace pal::native_v1::bootstrap {
IdentityInspection inspect_identity(std::string database) {
    using namespace identity;
    ResidentIdentityOwner owner;
    auto opened = owner.configure(transfer::move(database), Access::read_only);
    if (!opened)
        return opened;
    auto reply = owner.apply(RefreshIdentity{});
    if (!reply.storage)
        return transfer::move(reply).storage;
    auto snapshot = snapshot_json(transfer::move(reply).snapshot);
    if (!snapshot)
        return StorageReply{StorageCode::invalid};
    // Preserve arbitrary-width opaque values without re-parsing the snapshot.
    return "{\"status\":\"ok\",\"activation\":\"on_start\",\"state\":" + *snapshot + "}";
}
}
