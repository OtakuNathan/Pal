#pragma once
#include <Python.h>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
namespace portal::image::arguments {
// Positional METH_VARARGS calls grant a borrow for the duration of the call.
// No PyObject or borrowed view is allowed to escape past conversion.
inline bool arity(PyObject* args, Py_ssize_t count) noexcept {
    if (PyTuple_Size(args) == count)
        return true;
    PyErr_SetString(PyExc_TypeError, "wrong number of positional arguments");
    return false;
}
// Match PyArg_ParseTuple's y# lifetime. An exporter requiring release
// cannot provide a view valid for the rest of this call.
inline std::optional<std::string_view> bytes(PyObject* value) noexcept {
    if (!PyObject_CheckBuffer(value) || Py_TYPE(value)->tp_as_buffer->bf_releasebuffer) {
        PyErr_SetString(PyExc_TypeError, "expected a read-only bytes-like object");
        return {};
    }
    Py_buffer buffer{};
    if (PyObject_GetBuffer(value, &buffer, PyBUF_SIMPLE) < 0)
        return {};
    auto data = static_cast<char const*>(buffer.buf);
    auto size = buffer.len;
    PyBuffer_Release(&buffer);
    if (size < 0 || (!data && size)) {
        PyErr_SetString(PyExc_BufferError, "invalid borrowed buffer");
        return {};
    }
    return std::string_view(data ? data : "", static_cast<std::size_t>(size));
}
inline std::optional<std::string> text(PyObject* value) noexcept {
    if (!PyUnicode_Check(value)) {
        PyErr_SetString(PyExc_TypeError, "expected a string");
        return {};
    }
    Py_ssize_t n{};
    auto* data = PyUnicode_AsUTF8AndSize(value, &n);
    if (!data)
        return {};
    return std::string(data, static_cast<std::size_t>(n));
}
inline std::optional<std::string> text_or_bytes(PyObject* value) {
    if (PyUnicode_Check(value))
        return text(value);
    auto view = bytes(value);
    if (!view)
        return {};
    return std::string(*view);
}
inline std::optional<int> integer(PyObject* value) noexcept {
    auto number = PyLong_AsLong(value);
    if (PyErr_Occurred())
        return {};
    if (number < std::numeric_limits<int>::min() || number > std::numeric_limits<int>::max()) {
        PyErr_SetString(PyExc_OverflowError, "integer does not fit C int");
        return {};
    }
    return static_cast<int>(number);
}
}
