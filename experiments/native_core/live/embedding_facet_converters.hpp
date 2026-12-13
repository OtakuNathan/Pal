#pragma once
#include "python_receipts.hpp"
namespace portal {
namespace migration = ::pal::native_v1::memory::embedding_resume;
inline PyObject*
embedding_provider_configuration(EmbeddingBackend::context_t& ctx,
                                 std::optional<::pal::native_v1::config::RuntimeConfig> config) {
    if (!config)
        return Py_NewRef(Py_None);
    auto value = std::move(*config);
    auto text = [&](std::string field) {
        return EmbeddingBackend::converter<std::string>::to(ctx, std::move(field));
    };
    image::Object urls(PyTuple_New(value.embedding_ollama_remote_base_urls.size()));
    if (!urls)
        return nullptr;
    for (std::size_t i = 0; i < value.embedding_ollama_remote_base_urls.size(); ++i) {
        auto* item = text(std::move(value.embedding_ollama_remote_base_urls[i]));
        if (!item)
            return nullptr;
        PyTuple_SET_ITEM(urls.get(), i, item);
    }
    return Py_BuildValue("(NNNNNNddd)", text(std::move(value.embedding_ollama_model_name)),
                         text(std::move(value.embedding_model_revision)),
                         text(std::move(value.embedding_text_processing_version)),
                         text(std::move(value.embedding_ollama_local_base_url)), urls.release(),
                         text(std::move(value.embedding_ollama_keep_alive)),
                         value.embedding_ollama_remote_timeout_seconds,
                         value.embedding_ollama_local_timeout_seconds,
                         value.embedding_ollama_fallback_cooldown_seconds);
}
template <> struct EmbeddingBackend::converter<migration::Request> {
    static PyObject* to(context_t& ctx, migration::Request value) {
        auto text = [&](std::string item) {
            return converter<std::string>::to(ctx, std::move(item));
        };
        return Py_BuildValue("(iNNNNNiiKN)", static_cast<int>(value.action),
                             text(std::move(value.generation)), text(std::move(value.patch)),
                             text(std::move(value.digest)), text(std::move(value.document)),
                             text(std::move(value.text)), static_cast<int>(value.remote_only),
                             static_cast<int>(value.rebuild),
                             static_cast<unsigned long long>(value.batch),
                             embedding_provider_configuration(ctx, std::move(value.configuration)));
    }
};
template <> struct EmbeddingBackend::converter<migration::Reply> {
    static optional<migration::Reply> from(context_t& ctx, PyObject* value) {
        if (!PyTuple_CheckExact(value) || PyTuple_GET_SIZE(value) != 5 ||
            !PyBool_Check(PyTuple_GET_ITEM(value, 0)) ||
            !PyLong_CheckExact(PyTuple_GET_ITEM(value, 4)) ||
            PyBool_Check(PyTuple_GET_ITEM(value, 4)))
            return {};
        auto error = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 1));
        auto identity = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 2));
        auto digest = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 3));
        auto count = PyLong_AsUnsignedLongLong(PyTuple_GET_ITEM(value, 4));
        if (PyErr_Occurred()) {
            PyErr_Clear();
            return {};
        }
        if (!error || !identity || !digest)
            return {};
        return migration::Reply{PyTuple_GET_ITEM(value, 0) == Py_True, std::move(*error),
                                std::move(*identity), std::move(*digest), count};
    }
};
}
