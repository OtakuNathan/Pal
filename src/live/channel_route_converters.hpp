#pragma once
namespace portal {
template <> struct py_backend::converter<::pal::native_v1::channel::UserRoute> {
    using Value = ::pal::native_v1::channel::UserRoute;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 5))
            return {};
        auto at = [raw](int index) { return PyTuple_GET_ITEM(raw, index); };
        auto endpoint = converter<std::string>::from(ctx, at(0)),
             channel = converter<std::string>::from(ctx, at(1)),
             target = converter<std::string>::from(ctx, at(2)),
             scope = converter<std::string>::from(ctx, at(3));
        if (!endpoint || !channel || !target || !scope)
            return {};
        std::optional<std::string> correlation;
        if (at(4) != Py_None) {
            auto value = converter<std::string>::from(ctx, at(4));
            if (!value)
                return {};
            correlation = std::move(*value);
        }
        return Value{std::move(*endpoint), std::move(*channel), std::move(*target),
                     std::move(*scope), std::move(correlation)};
    }
    static PyObject* to(context_t& ctx, Value value) {
        return history_py_detail::checked(Py_BuildValue(
            "(NNNNN)", converter<std::string>::to(ctx, std::move(value.endpoint)),
            converter<std::string>::to(ctx, std::move(value.channel)),
            converter<std::string>::to(ctx, std::move(value.reply_target)),
            converter<std::string>::to(ctx, std::move(value.scope)),
            value.correlation ? converter<std::string>::to(ctx, std::move(*value.correlation))
                              : Py_NewRef(Py_None)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::channel::UserRouteReceipt> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::channel::UserRouteReceipt value) {
        auto failure = value.failure;
        auto* route =
            value.value
                ? converter<::pal::native_v1::channel::UserRoute>::to(ctx, std::move(*value.value))
                : Py_NewRef(Py_None);
        return history_py_detail::checked(
            Py_BuildValue("(iiiiN)", static_cast<int>(failure.code), failure.system,
                          static_cast<int>(failure.extent), failure.cleanup, route));
    }
};
}
