#pragma once
namespace portal {
template <> struct py_backend::converter<::pal::native_v1::model::route_origin::Input> {
    using Input = ::pal::native_v1::model::route_origin::Input;
    static optional<Input> from(context_t&, PyObject* raw) {
        if (!PyTuple_CheckExact(raw) || (PyTuple_GET_SIZE(raw) != 6 && PyTuple_GET_SIZE(raw) != 7))
            return Input{false};
        Input result;
        result.fields.reserve(static_cast<std::size_t>(PyTuple_GET_SIZE(raw)));
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(raw); ++i) {
            auto* item = PyTuple_GET_ITEM(raw, i);
            if (i == 5 && item == Py_None)
                result.fields.emplace_back();
            else if (PyUnicode_CheckExact(item))
                result.fields.push_back(role_identity_py::unicode_points(item));
            else
                return Input{false};
        }
        return result;
    }
};
}
