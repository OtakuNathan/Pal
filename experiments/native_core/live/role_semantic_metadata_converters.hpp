#pragma once
namespace portal {
namespace role_metadata_py {
namespace meta = ::pal::native_v1::model::role_metadata;
inline meta::Keys keys(py_backend::context_t& ctx, PyObject* raw) {
    if (!PyTuple_CheckExact(raw))
        return {false};
    meta::Keys result;
    result.values.reserve(static_cast<std::size_t>(PyTuple_GET_SIZE(raw)));
    for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(raw); ++i) {
        auto* value = PyTuple_GET_ITEM(raw, i);
        if (!PyUnicode_CheckExact(value))
            return {false};
        auto text = py_backend::converter<std::string>::from(ctx, value);
        if (!text) {
            if (PyErr_Occurred())
                PyErr_Clear();
            return {false};
        }
        result.values.push_back(std::move(*text));
    }
    return result;
}
inline PyObject* indices(std::vector<std::size_t> values) {
    py_backend::object_ref output(
        history_py_detail::checked(PyTuple_New(static_cast<Py_ssize_t>(values.size()))),
        py_backend::ref_policy::owned);
    for (std::size_t i = 0; i < values.size(); ++i)
        PyTuple_SET_ITEM(output.get(), static_cast<Py_ssize_t>(i),
                         history_py_detail::checked(PyLong_FromSize_t(values[i])));
    return output.release();
}
}
template <> struct py_backend::converter<role_metadata_py::meta::Keys> {
    static optional<role_metadata_py::meta::Keys> from(context_t& ctx, PyObject* raw) {
        return role_metadata_py::keys(ctx, raw);
    }
};
template <> struct py_backend::converter<role_metadata_py::meta::Prepare> {
    using Input = role_metadata_py::meta::Prepare;
    static optional<Input> from(context_t& ctx, PyObject* raw) {
        if (!PyTuple_CheckExact(raw) || PyTuple_GET_SIZE(raw) != 4 ||
            !PyUnicode_CheckExact(PyTuple_GET_ITEM(raw, 0)) ||
            !PyUnicode_CheckExact(PyTuple_GET_ITEM(raw, 1)))
            return Input{false};
        auto scope = converter<std::string>::from(ctx, PyTuple_GET_ITEM(raw, 0));
        auto endpoint = converter<std::string>::from(ctx, PyTuple_GET_ITEM(raw, 1));
        auto* messages = PyTuple_GET_ITEM(raw, 3);
        if (!scope || !endpoint || !PyTuple_CheckExact(messages)) {
            if (PyErr_Occurred())
                PyErr_Clear();
            return Input{false};
        }
        Input result{true, std::move(*scope), std::move(*endpoint),
                     role_metadata_py::keys(ctx, PyTuple_GET_ITEM(raw, 2))};
        result.messages.reserve(static_cast<std::size_t>(PyTuple_GET_SIZE(messages)));
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(messages); ++i)
            result.messages.push_back(role_metadata_py::keys(ctx, PyTuple_GET_ITEM(messages, i)));
        return result;
    }
};
template <> struct py_backend::converter<role_metadata_py::meta::Projection> {
    using Projection = role_metadata_py::meta::Projection;
    static PyObject* to(context_t& ctx, Projection value) {
        py_backend::object_ref request(role_metadata_py::indices(std::move(value.request)),
                                       py_backend::ref_policy::owned);
        py_backend::object_ref messages(
            history_py_detail::checked(PyTuple_New(static_cast<Py_ssize_t>(value.messages.size()))),
            py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < value.messages.size(); ++i)
            PyTuple_SET_ITEM(messages.get(), static_cast<Py_ssize_t>(i),
                             role_metadata_py::indices(std::move(value.messages[i])));
        py_backend::object_ref overrides(history_py_detail::checked(PyTuple_New(
                                             static_cast<Py_ssize_t>(value.overrides.size()))),
                                         py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < value.overrides.size(); ++i) {
            auto& row = value.overrides[i];
            PyTuple_SET_ITEM(overrides.get(), static_cast<Py_ssize_t>(i),
                             history_py_detail::checked(Py_BuildValue(
                                 "(NN)", converter<std::string>::to(ctx, std::move(row.first)),
                                 converter<std::string>::to(ctx, std::move(row.second)))));
        }
        return history_py_detail::checked(Py_BuildValue("(iNNN)", static_cast<int>(value.code),
                                                        request.release(), messages.release(),
                                                        overrides.release()));
    }
};
}
