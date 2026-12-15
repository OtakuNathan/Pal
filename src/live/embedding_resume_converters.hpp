#pragma once
namespace portal {
using EmbeddingBackend = py_backend;
}
#include "embedding_facet_converters.hpp"
namespace portal {
template <> struct py_backend::converter<migration::Receipt> {
    static PyObject* to(context_t& ctx, migration::Receipt value) {
        return history_py_detail::checked(Py_BuildValue(
            "(iNNiiiiiiiiiiiii)", static_cast<int>(value.stage),
            converter<std::string>::to(ctx, std::move(value.record)),
            converter<std::string>::to(ctx, std::move(value.error)), value.native_code,
            value.system, value.sqlite, value.cleanup, static_cast<int>(value.journal),
            static_cast<int>(value.effects.recovered_guard),
            static_cast<int>(value.effects.recovered_marker),
            static_cast<int>(value.effects.snapshot), static_cast<int>(value.effects.reservation),
            static_cast<int>(value.effects.seal), static_cast<int>(value.effects.publication),
            static_cast<int>(value.effects.configuration),
            static_cast<int>(value.effects.declaration)));
    }
};
}
