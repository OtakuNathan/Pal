#pragma once
namespace portal {
namespace module_lifecycle_py {
using namespace ::pal::native_v1::kernel::lifecycle;
inline auto integer(PyObject* raw) {
    return history_py_detail::integer(raw);
}
inline PyObject* number(Number value) {
    return history_py_detail::checked(PyLong_FromUnsignedLongLong(value));
}
inline PyObject* text(py_backend::context_t& ctx, std::string value) {
    return history_py_detail::checked(
        py_backend::converter<std::string>::to(ctx, std::move(value)));
}
inline PyObject* owners(py_backend::context_t& ctx, std::vector<OwnerBinding> rows) {
    py_backend::object_ref out(history_py_detail::checked(PyTuple_New(rows.size())),
                               py_backend::ref_policy::owned);
    for (std::size_t i = 0; i < rows.size(); ++i)
        PyTuple_SET_ITEM(out.get(), i,
                         history_py_detail::checked(Py_BuildValue(
                             "(NN)", text(ctx, std::move(rows[i].id)), number(rows[i].token))));
    return out.release();
}
}
template <> struct py_backend::converter<::pal::native_v1::kernel::lifecycle::OwnerBinding> {
    using Value = ::pal::native_v1::kernel::lifecycle::OwnerBinding;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 2))
            return {};
        auto name = converter<std::string>::from(ctx, PyTuple_GET_ITEM(raw, 0));
        auto token = module_lifecycle_py::integer(PyTuple_GET_ITEM(raw, 1));
        if (!name || !token)
            return {};
        return Value{std::move(*name), *token};
    }
};
template <> struct py_backend::converter<::pal::native_v1::kernel::lifecycle::ModuleBinding> {
    using Value = ::pal::native_v1::kernel::lifecycle::ModuleBinding;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 2))
            return {};
        auto module = converter<std::string>::from(ctx, PyTuple_GET_ITEM(raw, 0)),
             owner = converter<std::string>::from(ctx, PyTuple_GET_ITEM(raw, 1));
        if (!module || !owner)
            return {};
        return Value{std::move(*module), std::move(*owner)};
    }
};
template <> struct py_backend::converter<::pal::native_v1::kernel::lifecycle::Request> {
    using Value = ::pal::native_v1::kernel::lifecycle::Request;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        using namespace module_lifecycle_py;
        if (!catalog_py_detail::tuple(raw, 3))
            return {};
        auto action = integer(PyTuple_GET_ITEM(raw, 0));
        auto module = converter<std::string>::from(ctx, PyTuple_GET_ITEM(raw, 1)),
             normalized = converter<std::string>::from(ctx, PyTuple_GET_ITEM(raw, 2));
        if (!action || *action > 1 || !module || !normalized)
            return {};
        return Value{static_cast<Action>(*action), std::move(*module), std::move(*normalized)};
    }
};
template <> struct py_backend::converter<::pal::native_v1::kernel::lifecycle::Resolution> {
    using Value = ::pal::native_v1::kernel::lifecycle::Resolution;
    static optional<Value> from(context_t&, PyObject* raw) {
        using namespace module_lifecycle_py;
        if (!catalog_py_detail::tuple(raw, 2))
            return {};
        auto ticket = integer(PyTuple_GET_ITEM(raw, 0));
        auto rows = PyTuple_GET_ITEM(raw, 1);
        if (!ticket || !PyTuple_CheckExact(rows))
            return {};
        Value result{*ticket, {}};
        result.rows.reserve(PyTuple_GET_SIZE(rows));
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(rows); ++i) {
            auto row = PyTuple_GET_ITEM(rows, i);
            if (!catalog_py_detail::tuple(row, 2))
                return {};
            auto token = integer(PyTuple_GET_ITEM(row, 0));
            auto matched = PyTuple_GET_ITEM(row, 1);
            if (!token || !PyBool_Check(matched))
                return {};
            result.rows.push_back({*token, matched == Py_True});
        }
        return result;
    }
};
template <> struct py_backend::converter<::pal::native_v1::kernel::lifecycle::Receipt> {
    using Value = ::pal::native_v1::kernel::lifecycle::Receipt;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        using namespace module_lifecycle_py;
        if (!catalog_py_detail::tuple(raw, 5))
            return {};
        auto ticket = integer(PyTuple_GET_ITEM(raw, 0)), owner = integer(PyTuple_GET_ITEM(raw, 1));
        auto module = converter<std::string>::from(ctx, PyTuple_GET_ITEM(raw, 2)),
             id = converter<std::string>::from(ctx, PyTuple_GET_ITEM(raw, 3)),
             status = converter<std::string>::from(ctx, PyTuple_GET_ITEM(raw, 4));
        if (!ticket || !owner || !module || !id || !status)
            return {};
        return Value{*ticket, *owner, std::move(*module), std::move(*id), std::move(*status)};
    }
};
template <> struct py_backend::converter<::pal::native_v1::kernel::lifecycle::Ticket> {
    using Value = ::pal::native_v1::kernel::lifecycle::Ticket;
    static optional<Value> from(context_t&, PyObject* raw) {
        auto ticket = module_lifecycle_py::integer(raw);
        return ticket ? optional<Value>(Value{*ticket}) : optional<Value>{};
    }
};
template <> struct py_backend::converter<::pal::native_v1::kernel::lifecycle::Route> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::kernel::lifecycle::Route value) {
        using namespace module_lifecycle_py;
        return history_py_detail::checked(
            Py_BuildValue("(iNNN)", static_cast<int>(value.code), number(value.ticket),
                          PyBool_FromLong(value.direct), owners(ctx, std::move(value.candidates))));
    }
};
template <> struct py_backend::converter<::pal::native_v1::kernel::lifecycle::Call> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::kernel::lifecycle::Call value) {
        using namespace module_lifecycle_py;
        return history_py_detail::checked(Py_BuildValue("(iNNN)", static_cast<int>(value.code),
                                                        number(value.ticket), number(value.owner),
                                                        text(ctx, std::move(value.owner_id))));
    }
};
template <> struct py_backend::converter<::pal::native_v1::kernel::lifecycle::View> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::kernel::lifecycle::View value) {
        using namespace module_lifecycle_py;
        py_backend::object_ref bindings(
            history_py_detail::checked(PyTuple_New(value.bindings.size())),
            py_backend::ref_policy::owned);
        py_backend::object_ref retained(
            history_py_detail::checked(PyTuple_New(value.retained.size())),
            py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < value.bindings.size(); ++i) {
            auto row = std::move(value.bindings[i]);
            PyTuple_SET_ITEM(
                bindings.get(), i,
                history_py_detail::checked(Py_BuildValue("(NN)", text(ctx, std::move(row.module)),
                                                         text(ctx, std::move(row.owner)))));
        }
        for (std::size_t i = 0; i < value.retained.size(); ++i)
            PyTuple_SET_ITEM(retained.get(), i, number(value.retained[i]));
        return history_py_detail::checked(
            Py_BuildValue("(iNNNN)", static_cast<int>(value.code),
                          owners(ctx, std::move(value.owners)), bindings.release(),
                          catalog_py_detail::strings_to(ctx, value.detached), retained.release()));
    }
};
}
