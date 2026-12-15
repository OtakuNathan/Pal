#pragma once
namespace portal {
namespace role_admission_py {
namespace admission = ::pal::native_v1::model::role_endpoint_admission;
inline std::optional<std::string> text(py_backend::context_t& ctx, PyObject* value) {
    if (!PyUnicode_CheckExact(value))
        return {};
    auto converted = py_backend::converter<std::string>::from(ctx, value);
    if (!converted) {
        if (PyErr_Occurred())
            PyErr_Clear();
        return {};
    }
    return std::move(*converted);
}
inline std::optional<admission::AliasRow> row(py_backend::context_t& ctx, PyObject* raw) {
    if (!PyTuple_CheckExact(raw) || PyTuple_GET_SIZE(raw) != 3)
        return {};
    auto identity = text(ctx, PyTuple_GET_ITEM(raw, 0));
    auto binding = text(ctx, PyTuple_GET_ITEM(raw, 1));
    auto* origin = PyTuple_GET_ITEM(raw, 2);
    if (!identity || !binding || !PyTuple_CheckExact(origin))
        return {};
    admission::AliasRow result{std::move(*identity), std::move(*binding)};
    if (result.binding.empty()) {
        if (PyTuple_GET_SIZE(origin) != 0)
            return {};
        return result;
    }
    auto size = PyTuple_GET_SIZE(origin);
    if (size != 6 && size != 7)
        return {};
    result.origin.reserve(static_cast<std::size_t>(size));
    for (Py_ssize_t i = 0; i < size; ++i) {
        auto* item = PyTuple_GET_ITEM(origin, i);
        if (item == Py_None && i == 5)
            result.origin.emplace_back();
        else if (PyUnicode_CheckExact(item))
            result.origin.push_back(role_identity_py::unicode_points(item));
        else
            return {};
    }
    return result;
}
}
template <> struct py_backend::converter<role_admission_py::admission::Selection> {
    using Input = role_admission_py::admission::Selection;
    static optional<Input> from(context_t& ctx, PyObject* raw) {
        using namespace role_admission_py;
        if (!PyTuple_CheckExact(raw) || PyTuple_GET_SIZE(raw) != 5 ||
            !PyBool_Check(PyTuple_GET_ITEM(raw, 3)))
            return Input{false};
        auto requested = text(ctx, PyTuple_GET_ITEM(raw, 0));
        auto preferred = text(ctx, PyTuple_GET_ITEM(raw, 1));
        auto active = text(ctx, PyTuple_GET_ITEM(raw, 2));
        auto* rows = PyTuple_GET_ITEM(raw, 4);
        if (!requested || !preferred || !active || !PyTuple_CheckExact(rows))
            return Input{false};
        Input result{true, std::move(*requested), std::move(*preferred), std::move(*active),
                     PyTuple_GET_ITEM(raw, 3) == Py_True};
        result.catalogue.reserve(static_cast<std::size_t>(PyTuple_GET_SIZE(rows)));
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(rows); ++i) {
            auto entry = row(ctx, PyTuple_GET_ITEM(rows, i));
            if (!entry)
                return Input{false};
            result.catalogue.push_back(std::move(*entry));
        }
        return result;
    }
};
template <> struct py_backend::converter<role_admission_py::admission::Proof> {
    using Input = role_admission_py::admission::Proof;
    static optional<Input> from(context_t& ctx, PyObject* raw) {
        if (!PyTuple_CheckExact(raw) || PyTuple_GET_SIZE(raw) != 4)
            return Input{false};
        auto requested_shape = role_admission_py::text(ctx, PyTuple_GET_ITEM(raw, 0));
        auto expected_shape = role_admission_py::text(ctx, PyTuple_GET_ITEM(raw, 1));
        auto requested_fingerprint = role_admission_py::text(ctx, PyTuple_GET_ITEM(raw, 2));
        auto expected_fingerprint = role_admission_py::text(ctx, PyTuple_GET_ITEM(raw, 3));
        if (!requested_shape || !expected_shape || !requested_fingerprint || !expected_fingerprint)
            return Input{false};
        return Input{true, std::move(*requested_shape), std::move(*expected_shape),
                     std::move(*requested_fingerprint), std::move(*expected_fingerprint)};
    }
};
template <> struct py_backend::converter<role_admission_py::admission::Verdict> {
    static PyObject* to(context_t&, role_admission_py::admission::Verdict value) {
        return history_py_detail::checked(PyLong_FromLong(static_cast<long>(value.code)));
    }
};
}
