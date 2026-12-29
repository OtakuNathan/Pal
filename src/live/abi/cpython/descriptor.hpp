#pragma once
#include <Python.h>
#include <array>

namespace portal::image {
// A manifest is immutable. CPython retains a writable module record and
// writable method descriptors for the life of its image. Only their exact
// ABI types have static mutable storage, keyed by the declaration itself.
struct Module {
    char const* name;
    PyMethodDef* methods;
    Py_ssize_t size = -1;
};
namespace abi {
// New owning credit, including on CPython versions exposing None as
// the address of an immortal static. Never transfer the borrowed sentinel.
inline PyObject* owned_none() noexcept {
#if PY_VERSION_HEX >= 0x030d0000
    return Py_GetConstant(Py_CONSTANT_NONE);
#else
    return Py_NewRef(Py_None);
#endif
}
template <Module const* Manifest> PyObject* instantiate() noexcept {
    static PyModuleDef record{PyModuleDef_HEAD_INIT,
                              Manifest->name,
                              nullptr,
                              Manifest->size,
                              Manifest->methods,
                              nullptr,
                              nullptr,
                              nullptr,
                              nullptr};
    return PyModule_Create(&record);
}
template <PyMethodDef const* Manifest> PyObject* bind(PyObject* capsule) noexcept {
    static PyMethodDef record = *Manifest;
    return PyCFunction_New(&record, capsule);
}
template <auto Manifest> PyMethodDef* methods() noexcept {
    static std::array<PyMethodDef, Manifest->size()> table = *Manifest;
    return table.data();
}
}
}
