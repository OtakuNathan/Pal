#pragma once
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "python_receipts.hpp"
namespace portal::image {
namespace auth = ::pal::native_v1::history::role_checkpoint_auth;
namespace checkpoint = ::pal::native_v1::history::role_checkpoint_file;
template <> struct Codec<auth::Receipt> {
    static Object to(auth::Receipt value) noexcept {
        ::pal::native_v1::security::fernet::Cleansed private_text(
            std::exchange(value.plaintext, {}));
        auto opened = Codec<std::string>::to(private_text.value);
        if (!opened)
            return {};
        return receipt(static_cast<int>(value.code), ::pal::native_v1::transfer::move(opened),
                       std::exchange(value.field, {}));
    }
};
template <> struct Codec<auth::SealReceipt> {
    static Object to(auth::SealReceipt value) noexcept {
        return receipt(static_cast<int>(value.code), value.system,
                       std::exchange(value.envelope, {}), std::exchange(value.field, {}));
    }
};
template <> struct Codec<checkpoint::Receipt> {
    static Object to(checkpoint::Receipt value) noexcept {
        return receipt(static_cast<int>(value.code), static_cast<int>(value.stage), value.system,
                       static_cast<int>(value.extent), value.cleanup, std::exchange(value.raw, {}));
    }
};
template <> struct Codec<checkpoint::InventoryReceipt> {
    static Object to(checkpoint::InventoryReceipt value) noexcept {
        auto count = value.sessions.size();
        auto sessions = sequence(count, [items = std::exchange(value.sessions, {})](std::size_t i) {
            return Codec<std::string>::to(items[i]);
        });
        if (!sessions)
            return {};
        return receipt(::pal::native_v1::transfer::move(value).status,
                       ::pal::native_v1::transfer::move(sessions));
    }
};
}
