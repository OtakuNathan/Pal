#pragma once
namespace portal {
template <> struct py_backend::converter<::pal::native_v1::control::PendingKey> {
    using Input = ::pal::native_v1::control::PendingKey;
    static optional<Input> from(context_t& ctx, PyObject* value) {
        if (!catalog_py_detail::tuple(value, 2))
            return {};
        auto scope = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(value, 0)),
             kind = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(value, 1));
        if (!scope || !kind)
            return {};
        return Input{std::move(*scope), std::move(*kind)};
    }
};
template <> struct py_backend::converter<::pal::native_v1::control::PendingPublication> {
    using Input = ::pal::native_v1::control::PendingPublication;
    static optional<Input> from(context_t& ctx, PyObject* value) {
        if (!catalog_py_detail::tuple(value, 6))
            return {};
        auto scope = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(value, 0)),
             kind = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(value, 1));
        auto id = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(value, 2));
        auto deadline = history_py_detail::integer(PyTuple_GET_ITEM(value, 3));
        auto* sensitive = PyTuple_GET_ITEM(value, 4);
        auto stage = history_py_detail::integer(PyTuple_GET_ITEM(value, 5));
        if (!scope || !kind || !id || !deadline || !PyBool_Check(sensitive) || !stage ||
            *stage < 1 || *stage > 3)
            return {};
        return Input{{std::move(*scope), std::move(*kind)},
                     std::move(*id),
                     *deadline,
                     sensitive == Py_True,
                     static_cast<::pal::native_v1::control::PendingStage>(*stage)};
    }
};
template <> struct py_backend::converter<::pal::native_v1::control::PendingTransition> {
    using Input = ::pal::native_v1::control::PendingTransition;
    static optional<Input> from(context_t& ctx, PyObject* value) {
        if (!catalog_py_detail::tuple(value, 6))
            return {};
        auto scope = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(value, 0)),
             kind = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(value, 1));
        auto id = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(value, 2));
        auto token = history_py_detail::integer(PyTuple_GET_ITEM(value, 3)),
             event = history_py_detail::integer(PyTuple_GET_ITEM(value, 4)),
             time = history_py_detail::integer(PyTuple_GET_ITEM(value, 5));
        if (!scope || !kind || !id || !token || !event || *event > 6 || !time)
            return {};
        return Input{{std::move(*scope), std::move(*kind)},
                     std::move(*id),
                     *token,
                     static_cast<::pal::native_v1::control::PendingEvent>(*event),
                     *time};
    }
};
template <> struct py_backend::converter<::pal::native_v1::control::PendingReceipt> {
    static PyObject* to(context_t&, ::pal::native_v1::control::PendingReceipt value) {
        return history_py_detail::checked(Py_BuildValue(
            "(iKKiO)", static_cast<int>(value.code), static_cast<unsigned long long>(value.token),
            static_cast<unsigned long long>(value.retired), static_cast<int>(value.stage),
            value.confirmed ? Py_True : Py_False));
    }
};
template <> struct py_backend::converter<::pal::native_v1::control::RetiredControls> {
    static PyObject* to(context_t&, ::pal::native_v1::control::RetiredControls value) {
        using history_py_detail::checked;
        py_backend::object_ref tokens(checked(PyTuple_New(value.tokens.size())),
                                      py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < value.tokens.size(); ++i)
            PyTuple_SET_ITEM(tokens.get(), i,
                             checked(PyLong_FromUnsignedLongLong(value.tokens[i])));
        return checked(Py_BuildValue("(iO)", static_cast<int>(value.code), tokens.get()));
    }
};
}
