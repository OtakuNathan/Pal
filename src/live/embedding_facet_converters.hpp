#pragma once
#include "../include/pal_native/transfer.hpp"
#include "python_receipts.hpp"
namespace portal {
namespace migration = ::pal::native_v1::memory::embedding_resume;
namespace image {
// Both import backends speak the same positional protocol. Conversion owns
// all new Python references and never retains a borrowed Python argument.
inline Object
embedding_provider_configuration(std::optional<::pal::native_v1::config::RuntimeConfig> config) {
    if (!config)
        return none();
    auto value = ::pal::native_v1::transfer::move(config).value();
    const auto count = value.embedding_ollama_remote_base_urls.size();
    auto urls = sequence(count, [list = std::exchange(value.embedding_ollama_remote_base_urls, {})](
                                    std::size_t i) { return Codec<std::string>::to(list[i]); });
    if (!urls)
        return {};
    return receipt(std::exchange(value.embedding_ollama_model_name, {}),
                   std::exchange(value.embedding_model_revision, {}),
                   std::exchange(value.embedding_text_processing_version, {}),
                   std::exchange(value.embedding_ollama_local_base_url, {}),
                   ::pal::native_v1::transfer::move(urls),
                   std::exchange(value.embedding_ollama_keep_alive, {}),
                   Object(PyFloat_FromDouble(value.embedding_ollama_remote_timeout_seconds)),
                   Object(PyFloat_FromDouble(value.embedding_ollama_local_timeout_seconds)),
                   Object(PyFloat_FromDouble(value.embedding_ollama_fallback_cooldown_seconds)));
}
template <> struct Codec<migration::Request> {
    static Object to(migration::Request value) {
        auto configuration =
            embedding_provider_configuration(std::exchange(value.configuration, {}));
        if (!configuration)
            return {};
        return receipt(static_cast<int>(value.action), std::exchange(value.generation, {}),
                       std::exchange(value.patch, {}), std::exchange(value.digest, {}),
                       std::exchange(value.document, {}), std::exchange(value.text, {}),
                       static_cast<int>(value.remote_only), static_cast<int>(value.rebuild),
                       static_cast<unsigned long long>(value.batch),
                       ::pal::native_v1::transfer::move(configuration));
    }
};
template <> struct Codec<migration::Reply> {
    static optional<migration::Reply> from(PyObject* value) {
        if (!PyTuple_CheckExact(value) || PyTuple_Size(value) != 5 ||
            !PyBool_Check(PyTuple_GetItem(value, 0)) ||
            !PyLong_CheckExact(PyTuple_GetItem(value, 4)) ||
            PyBool_Check(PyTuple_GetItem(value, 4)))
            return {};
        auto error = Codec<std::string>::from(PyTuple_GetItem(value, 1));
        auto identity = Codec<std::string>::from(PyTuple_GetItem(value, 2));
        auto digest = Codec<std::string>::from(PyTuple_GetItem(value, 3));
        auto count = PyLong_AsUnsignedLongLong(PyTuple_GetItem(value, 4));
        if (PyErr_Occurred()) {
            PyErr_Clear();
            return {};
        }
        if (!error || !identity || !digest)
            return {};
        return migration::Reply{PyObject_IsTrue(PyTuple_GetItem(value, 0)) == 1,
                                std::exchange(*error, {}), std::exchange(*identity, {}),
                                std::exchange(*digest, {}), count};
    }
};
}
}
