#include "role_checkpoint_auth_binding.hpp"
#include "role_memory_source_binding.hpp"

#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Manager guard implementation requires exception-disabled compilation
#endif

namespace portal::pal_live {
::pal::native_v1::history::role_checkpoint_file::InventoryReceipt
RoleCheckpointAuthentication::inventory_current(std::string root) const noexcept {
    namespace f = ::pal::native_v1::history::role_checkpoint_file;
    if (!valid_)
        return {{f::Code::invalid_version}, {}};
    return f::inventory(std::move(root));
}
::pal::native_v1::history::role_checkpoint_file::Receipt
RoleCheckpointAuthentication::retire_current(std::string root, std::string session) const noexcept {
    namespace f = ::pal::native_v1::history::role_checkpoint_file;
    if (!valid_)
        return {f::Code::invalid_version};
    return f::retire(std::move(root), std::move(session));
}
::pal::native_v1::history::role_checkpoint_file::Receipt
RoleCheckpointAuthentication::read_current(std::string root, std::string session) const noexcept {
    namespace f = ::pal::native_v1::history::role_checkpoint_file;
    if (!valid_)
        return {f::Code::invalid_version};
    return f::read(std::move(root), std::move(session));
}
::pal::native_v1::history::role_checkpoint_file::Receipt
RoleCheckpointAuthentication::publish_current(std::string root, std::string session,
                                              std::string raw) const noexcept {
    namespace f = ::pal::native_v1::history::role_checkpoint_file;
    if (!valid_)
        return {f::Code::invalid_version};
    return f::publish(std::move(root), std::move(session), std::move(raw));
}
::pal::native_v1::history::role_checkpoint_auth::SealReceipt
RoleCheckpointAuthentication::seal(std::string root, std::string raw) const noexcept {
    namespace a = ::pal::native_v1::history::role_checkpoint_auth;
    if (!valid_) {
        ::pal::native_v1::security::fernet::Cleansed rejected(std::move(raw));
        return {a::Code::invalid_version};
    }
    return a::seal(std::move(root), std::move(raw));
}
::pal::native_v1::history::role_checkpoint_auth::Receipt
RoleCheckpointAuthentication::admit_public(std::string envelope) const noexcept {
    namespace a = ::pal::native_v1::history::role_checkpoint_auth;
    if (!valid_)
        return {a::Code::invalid_version};
    auto admitted = a::decode_envelope(envelope);
    if (auto* failure = std::get_if<a::Receipt>(&admitted))
        return std::move(*failure);
    // Header admission is strictly keyless and never releases plaintext.
    return {a::Code::ok};
}
::pal::native_v1::history::role_checkpoint_auth::Receipt
RoleCheckpointAuthentication::authenticate(std::string root, std::string envelope) const noexcept {
    namespace a = ::pal::native_v1::history::role_checkpoint_auth;
    if (!valid_)
        return {a::Code::invalid_version};
    return a::authenticate(std::move(root), std::move(envelope));
}
::pal::native_v1::history::role_memory_source::Receipt
RoleMemorySourceValidation::observe(std::string source) const noexcept {
    namespace guard = ::pal::native_v1::history::role_memory_source;
    if (!valid_)
        return {guard::Code::invalid_version};
    return guard::verify(root_, std::move(source));
}
}
