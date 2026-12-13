#pragma once
namespace portal::history_py_detail {
inline PyObject* checked(PyObject* value) {
    if (!value)
        throw py_backend::python_error("history Portal conversion failed");
    return value;
}
}
