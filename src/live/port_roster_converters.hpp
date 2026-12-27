#pragma once
namespace portal {
template <> struct py_backend::converter<::pal::native_v1::kernel::PortBinding> {
    using Value = ::pal::native_v1::kernel::PortBinding;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 2))
            return {};
        auto name = converter<std::string>::from(ctx, PyTuple_GET_ITEM(raw, 0));
        auto token = history_py_detail::integer(PyTuple_GET_ITEM(raw, 1));
        if (!name || !token)
            return {};
        return Value{std::move(*name), *token};
    }
    static PyObject* to(context_t& ctx, Value value) {
        return history_py_detail::checked(
            Py_BuildValue("(NK)", converter<std::string>::to(ctx, std::move(value.name)),
                          static_cast<unsigned long long>(value.token)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::kernel::PortBatch> {
    using Value = ::pal::native_v1::kernel::PortBatch;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        if (!PyTuple_CheckExact(raw))
            return {};
        Value result;
        result.rows.reserve(PyTuple_GET_SIZE(raw));
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(raw); ++i) {
            auto row = converter<::pal::native_v1::kernel::PortBinding>::from(
                ctx, PyTuple_GET_ITEM(raw, i));
            if (!row)
                return {};
            result.rows.push_back(std::move(*row));
        }
        return result;
    }
};
template <> struct py_backend::converter<::pal::native_v1::kernel::PortLookup> {
    static PyObject* to(context_t&, ::pal::native_v1::kernel::PortLookup value) {
        return history_py_detail::checked(Py_BuildValue(
            "(iKK)", static_cast<int>(value.code), static_cast<unsigned long long>(value.contract),
            static_cast<unsigned long long>(value.payload)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::kernel::PortReceipt> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::kernel::PortReceipt value) {
        py_backend::object_ref rows(history_py_detail::checked(PyTuple_New(value.changes.size())),
                                    py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < value.changes.size(); ++i) {
            auto row = std::move(value.changes[i]);
            PyTuple_SET_ITEM(rows.get(), i,
                             history_py_detail::checked(Py_BuildValue(
                                 "(NKK)", converter<std::string>::to(ctx, std::move(row.name)),
                                 static_cast<unsigned long long>(row.previous),
                                 static_cast<unsigned long long>(row.current))));
        }
        return history_py_detail::checked(
            Py_BuildValue("(iN)", static_cast<int>(value.code), rows.release()));
    }
};
template <> struct py_backend::converter<::pal::native_v1::kernel::PortView> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::kernel::PortView value) {
        py_backend::object_ref rows(history_py_detail::checked(PyTuple_New(value.rows.size())),
                                    py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < value.rows.size(); ++i)
            PyTuple_SET_ITEM(rows.get(), i,
                             converter<::pal::native_v1::kernel::PortBinding>::to(
                                 ctx, std::move(value.rows[i])));
        return history_py_detail::checked(
            Py_BuildValue("(iN)", static_cast<int>(value.code), rows.release()));
    }
};
}
