#pragma once
#include "../include/pal_native/transfer.hpp"
#include "embedding_facet_converters.hpp"
namespace portal {
// py_backend requires the noncopyable mixed-interpreter context by reference.
template <> struct py_backend::converter<migration::Request> {
    static PyObject* to(context_t&, migration::Request value) {
        return history_py_detail::checked(
            image::Codec<migration::Request>::to(::pal::native_v1::transfer::move(value))
                .release());
    }
};
template <> struct py_backend::converter<migration::Reply> {
    static optional<migration::Reply> from(context_t&, PyObject* row) {
        return image::Codec<migration::Reply>::from(row);
    }
};
template <> struct py_backend::converter<migration::Receipt> {
    static PyObject* to(context_t& ctx, migration::Receipt value) {
        return history_py_detail::checked(Py_BuildValue(
            "(iNNiiiiiiiiiiiii)", static_cast<int>(value.stage),
            converter<std::string>::to(ctx, std::exchange(value.record, {})),
            converter<std::string>::to(ctx, std::exchange(value.error, {})), value.native_code,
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
