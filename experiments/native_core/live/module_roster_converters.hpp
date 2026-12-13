#pragma once
namespace portal {
template <> struct py_backend::converter<::pal::native_v1::kernel::ModuleWorkCommand> {
    using Value = ::pal::native_v1::kernel::ModuleWorkCommand;
    static optional<Value> from(context_t&, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 3))
            return {};
        auto ticket = history_py_detail::integer(PyTuple_GET_ITEM(raw, 0)),
             action = history_py_detail::integer(PyTuple_GET_ITEM(raw, 1)),
             token = history_py_detail::integer(PyTuple_GET_ITEM(raw, 2));
        if (!ticket || !action || !token || *action > 4)
            return {};
        return Value{*ticket, static_cast<::pal::native_v1::kernel::ModuleWorkAction>(*action),
                     *token};
    }
};
template <> struct py_backend::converter<::pal::native_v1::kernel::ModuleWorkReceipt> {
    static PyObject* to(context_t&, ::pal::native_v1::kernel::ModuleWorkReceipt value) {
        return history_py_detail::checked(Py_BuildValue(
            "(iKKN)", static_cast<int>(value.code), static_cast<unsigned long long>(value.token),
            static_cast<unsigned long long>(value.active), PyBool_FromLong(value.retired)));
    }
};

template <> struct py_backend::converter<::pal::native_v1::kernel::ModuleClaim> {
    using Value = ::pal::native_v1::kernel::ModuleClaim;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 2))
            return {};
        auto id = converter<std::string>::from(ctx, PyTuple_GET_ITEM(raw, 0));
        auto payload = history_py_detail::integer(PyTuple_GET_ITEM(raw, 1));
        if (!id || !payload)
            return {};
        return Value{std::move(*id), *payload};
    }
};
template <> struct py_backend::converter<::pal::native_v1::kernel::ModuleRelease> {
    using Value = ::pal::native_v1::kernel::ModuleRelease;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 2))
            return {};
        auto id = converter<std::string>::from(ctx, PyTuple_GET_ITEM(raw, 0));
        auto ticket = history_py_detail::integer(PyTuple_GET_ITEM(raw, 1));
        if (!id || !ticket)
            return {};
        return Value{std::move(*id), *ticket};
    }
};
template <> struct py_backend::converter<::pal::native_v1::kernel::ModuleReceipt> {
    static PyObject* to(context_t&, ::pal::native_v1::kernel::ModuleReceipt value) {
        return history_py_detail::checked(Py_BuildValue(
            "(iKK)", static_cast<int>(value.code), static_cast<unsigned long long>(value.ticket),
            static_cast<unsigned long long>(value.payload)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::kernel::ModuleView> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::kernel::ModuleView value) {
        py_backend::object_ref rows(history_py_detail::checked(PyTuple_New(value.rows.size())),
                                    py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < value.rows.size(); ++i) {
            auto row = std::move(value.rows[i]);
            PyTuple_SET_ITEM(rows.get(), i,
                             history_py_detail::checked(Py_BuildValue(
                                 "(NKK)", converter<std::string>::to(ctx, std::move(row.id)),
                                 static_cast<unsigned long long>(row.ticket),
                                 static_cast<unsigned long long>(row.payload))));
        }
        return history_py_detail::checked(
            Py_BuildValue("(iN)", static_cast<int>(value.code), rows.release()));
    }
};
}
