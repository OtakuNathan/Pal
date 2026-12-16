#pragma once
namespace portal {
template <> struct py_backend::converter<::pal::native_v1::presentation::Extent> {
    using Extent = ::pal::native_v1::presentation::Extent;
    static optional<Extent> from(context_t&, PyObject* raw) {
        if (!PyLong_CheckExact(raw))
            return {};
        auto value = PyLong_AsSize_t(raw);
        if (PyErr_Occurred())
            return {};
        return Extent{value};
    }
    static PyObject* to(context_t&, Extent value) {
        return PyLong_FromSize_t(value.value);
    }
};
template <> struct py_backend::converter<::pal::native_v1::presentation::Text> {
    using Text = ::pal::native_v1::presentation::Text;
    static optional<Text> from(context_t&, PyObject* value) {
        if (!PyUnicode_Check(value))
            return {};
#if PY_VERSION_HEX < 0x030C0000
        if (PyUnicode_READY(value) < 0)
            return {};
#endif
        auto n = static_cast<std::size_t>(PyUnicode_GET_LENGTH(value));
        switch (PyUnicode_KIND(value)) {
        case PyUnicode_1BYTE_KIND:
            return Text{std::span<std::uint8_t const>{PyUnicode_1BYTE_DATA(value), n}};
        case PyUnicode_2BYTE_KIND:
            return Text{std::span<std::uint16_t const>{PyUnicode_2BYTE_DATA(value), n}};
        case PyUnicode_4BYTE_KIND:
            return Text{std::span<std::uint32_t const>{PyUnicode_4BYTE_DATA(value), n}};
        }
        return {};
    }
    static PyObject* to(context_t&, Text const& value) {
        return std::visit(
            [](auto units) {
                if (units.empty())
                    return PyUnicode_FromStringAndSize("", 0);
                return PyUnicode_FromKindAndData(sizeof(typename decltype(units)::value_type),
                                                 units.data(),
                                                 static_cast<Py_ssize_t>(units.size()));
            },
            value.units);
    }
};
template <> struct py_backend::converter<::pal::native_v1::presentation::Reserve> {
    static PyObject* to(context_t&, ::pal::native_v1::presentation::Reserve value) {
        if (value == ::pal::native_v1::presentation::Reserve::exhausted)
            return PyErr_NoMemory();
        return Py_NewRef(Py_None);
    }
};
template <> struct py_backend::converter<::pal::native_v1::presentation::Delivery> {
    static PyObject* to(context_t&, ::pal::native_v1::presentation::Delivery value) {
        if (value == ::pal::native_v1::presentation::Delivery::unreserved) {
            PyErr_SetString(PyExc_RuntimeError, "channel preview exceeded reserved storage");
            return nullptr;
        }
        return Py_NewRef(Py_None);
    }
};
}
