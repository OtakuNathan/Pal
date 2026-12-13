#pragma once
namespace portal {
namespace reply_stream_py_detail {
namespace domain = ::pal::native_v1::persistence::reply_stream;
template <class Value> optional<Value> from(py_backend::context_t& ctx, PyObject* raw) {
    if (!catalog_py_detail::tuple(raw, 3))
        return {};
    auto turn = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 0));
    auto text = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 1));
    auto timestamp = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 2));
    if (!turn || !text || !timestamp)
        return {};
    return Value{std::move(*turn), std::move(*text), std::move(*timestamp)};
}
}
template <> struct py_backend::converter<::pal::native_v1::persistence::reply_stream::Delta> {
    using Value = ::pal::native_v1::persistence::reply_stream::Delta;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        return reply_stream_py_detail::from<Value>(ctx, raw);
    }
};
template <> struct py_backend::converter<::pal::native_v1::persistence::reply_stream::Completion> {
    using Value = ::pal::native_v1::persistence::reply_stream::Completion;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        return reply_stream_py_detail::from<Value>(ctx, raw);
    }
};
template <> struct py_backend::converter<::pal::native_v1::persistence::reply_stream::Reply> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::persistence::reply_stream::Reply value) {
        return history_py_detail::checked(
            Py_BuildValue("(NN)", converter<std::string>::to(ctx, std::move(value.text)),
                          converter<std::string>::to(ctx, std::move(value.timestamp))));
    }
};
template <> struct py_backend::converter<::pal::native_v1::persistence::reply_stream::Pending> {
    static PyObject* to(context_t& ctx,
                        ::pal::native_v1::persistence::reply_stream::Pending value) {
        return catalog_py_detail::strings_to(ctx, value.turns);
    }
};
}
