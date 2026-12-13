#pragma once
#include "python_receipts.hpp"
namespace portal::image {
namespace auth = ::pal::native_v1::history::role_checkpoint_auth;
namespace checkpoint = ::pal::native_v1::history::role_checkpoint_file;
template <> struct Codec<auth::Receipt> {
    static Object to(auth::Receipt value) noexcept {
        ::pal::native_v1::security::fernet::Cleansed private_text(std::move(value.plaintext));
        Object opened(PyUnicode_DecodeUTF8(private_text.value.data(),
                                           static_cast<Py_ssize_t>(private_text.value.size()),
                                           "strict"));
        if (!opened)
            return {};
        return receipt(static_cast<int>(value.code), std::move(opened), std::move(value.field));
    }
};
template <> struct Codec<auth::SealReceipt> {
    static Object to(auth::SealReceipt value) noexcept {
        return receipt(static_cast<int>(value.code), value.system, std::move(value.envelope),
                       std::move(value.field));
    }
};
template <> struct Codec<checkpoint::Receipt> {
    static Object to(checkpoint::Receipt value) noexcept {
        return receipt(static_cast<int>(value.code), static_cast<int>(value.stage), value.system,
                       static_cast<int>(value.extent), value.cleanup, std::move(value.raw));
    }
};
template <> struct Codec<checkpoint::InventoryReceipt> {
    static Object to(checkpoint::InventoryReceipt value) noexcept {
        auto sessions = sequence(value.sessions.size(), [&](std::size_t i) {
            return Codec<std::string>::to(value.sessions[i]);
        });
        if (!sessions)
            return {};
        return receipt(std::move(value.status), std::move(sessions));
    }
};
}
