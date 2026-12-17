#pragma once
namespace portal {
namespace role_view_py = ::pal::native_v1::model::role_endpoint_view;
template <> struct py_backend::converter<role_view_py::Rows> {
    static optional<role_view_py::Rows> from(context_t& ctx, PyObject* raw) {
        if (!PyTuple_CheckExact(raw))
            return {};
        role_view_py::Rows result;
        result.values.reserve(static_cast<std::size_t>(PyTuple_GET_SIZE(raw)));
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(raw); ++i) {
            auto* row = PyTuple_GET_ITEM(raw, i);
            if (!PyTuple_CheckExact(row) || PyTuple_GET_SIZE(row) != 4 ||
                !PyBool_Check(PyTuple_GET_ITEM(row, 1)))
                return {};
            auto id = converter<std::string>::from(ctx, PyTuple_GET_ITEM(row, 0));
            if (!id)
                return {};
            role_view_py::Row value{std::move(*id), PyTuple_GET_ITEM(row, 1) == Py_True};
            if (auto* field = PyTuple_GET_ITEM(row, 2); field != Py_None) {
                auto parsed = history_py_detail::integer(field);
                if (!parsed)
                    return {};
                value.output = *parsed;
            }
            if (auto* field = PyTuple_GET_ITEM(row, 3); field != Py_None) {
                auto parsed = history_py_detail::integer(field);
                if (!parsed)
                    return {};
                value.context = *parsed;
            }
            result.values.push_back(std::move(value));
        }
        return result;
    }
};
template <> struct py_backend::converter<role_view_py::Query> {
    static optional<role_view_py::Query> from(context_t& ctx, PyObject* raw) {
        if (!PyTuple_CheckExact(raw) || PyTuple_GET_SIZE(raw) != 3)
            return {};
        auto identity = converter<std::string>::from(ctx, PyTuple_GET_ITEM(raw, 0));
        auto fallback = history_py_detail::integer(PyTuple_GET_ITEM(raw, 2));
        if (!identity || !fallback)
            return {};
        std::optional<std::uint64_t> requested;
        if (auto* field = PyTuple_GET_ITEM(raw, 1); field != Py_None) {
            auto parsed = history_py_detail::integer(field);
            if (!parsed)
                return {};
            requested = *parsed;
        }
        return role_view_py::Query{std::move(*identity), requested, *fallback};
    }
};
template <> struct py_backend::converter<role_view_py::Route> {
    static PyObject* to(context_t&, role_view_py::Route value) {
        auto* index = value.index ? PyLong_FromSize_t(*value.index) : Py_NewRef(Py_None);
        if (!index)
            return nullptr;
        return history_py_detail::checked(Py_BuildValue("(iNi)", static_cast<int>(value.code),
                                                        index, static_cast<int>(value.limit)));
    }
};
template <> struct py_backend::converter<role_view_py::Budget> {
    static PyObject* to(context_t&, role_view_py::Budget value) {
        return history_py_detail::checked(Py_BuildValue(
            "(iK)", static_cast<int>(value.code), static_cast<unsigned long long>(value.value)));
    }
};
template <> struct py_backend::converter<role_view_py::OverrideInput> {
    static optional<role_view_py::OverrideInput> from(context_t& ctx, PyObject* raw) {
        if (!PyTuple_CheckExact(raw) || PyTuple_GET_SIZE(raw) != 2 ||
            !PyUnicode_CheckExact(PyTuple_GET_ITEM(raw, 0)) ||
            !PyUnicode_CheckExact(PyTuple_GET_ITEM(raw, 1)))
            return role_view_py::OverrideInput{false};
        auto requested = converter<std::string>::from(ctx, PyTuple_GET_ITEM(raw, 0));
        auto capacity = converter<std::string>::from(ctx, PyTuple_GET_ITEM(raw, 1));
        if (!requested || !capacity) {
            if (PyErr_Occurred())
                PyErr_Clear();
            return role_view_py::OverrideInput{false};
        }
        return role_view_py::OverrideInput{true, std::move(*requested), std::move(*capacity)};
    }
};
template <> struct py_backend::converter<role_view_py::OverrideReceipt> {
    static PyObject* to(context_t&, role_view_py::OverrideReceipt value) {
        return history_py_detail::checked(
            Py_BuildValue("(ii)", static_cast<int>(value.code), static_cast<int>(value.source)));
    }
};
}
