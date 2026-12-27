#pragma once
#include <Python.h>
#include <memory>
#include <cstring>
#include <limits>

namespace portal::image {
// Own exactly one CPython new reference until an API explicitly steals it.
// Construction and destruction run under the GIL.
struct Decref {
    void operator()(PyObject* value) const noexcept {
        Py_DECREF(value);
    }
};
using Object = std::unique_ptr<PyObject, Decref>;
// CPython borrows the method descriptor for the lifetime of the function.
// Give it stable image storage. PyCFunction_New retains self on success;
// a creation error unwinds the capsule or the original native owner.
class Callback final {
    PyMethodDef method_;

  public:
    constexpr Callback(char const* name, PyCFunction call, int flags)
        : method_{name, call, flags, nullptr} {}
    Callback(Callback const&) = delete;
    Callback& operator=(Callback const&) = delete;
    template <class T>
    Object bind(std::unique_ptr<T> owner, const char* label,
                PyCapsule_Destructor release) noexcept {
        if (!owner)
            return Object(PyErr_NoMemory());
        auto* raw = owner.release();
        auto* capsule = PyCapsule_New(raw, label, release);
        if (!capsule) {
            std::unique_ptr<T> reclaim(raw);
            return {};
        }
        Object retained(capsule);
        return Object(PyCFunction_New(&method_, capsule));
    }
};
// An empty Py_BuildValue format supplies an owned None on all supported CPython versions.
inline Object none() noexcept {
    return Object(Py_BuildValue(""));
}
// Allocate the Python-owned byte string once, filling it before publication.
inline Object copy_bytes(std::unique_ptr<char[]> source, std::size_t count) noexcept {
    if (count > static_cast<std::size_t>(PY_SSIZE_T_MAX))
        return Object(PyErr_NoMemory());
    Object result(PyBytes_FromStringAndSize(nullptr, static_cast<Py_ssize_t>(count)));
    if (result && count)
        std::memcpy(PyBytes_AS_STRING(result.get()), source.get(), count);
    return result;
}

// CPython keeps the module definition for the module lifetime. Place it
// in the exporting image and give each import a new owning reference.
class Module final {
    PyModuleDef definition_;

  public:
    constexpr Module(char const* name, PyMethodDef* methods, Py_ssize_t size = -1) noexcept
        : definition_{PyModuleDef_HEAD_INIT,
                      name,
                      nullptr,
                      size,
                      methods,
                      nullptr,
                      nullptr,
                      nullptr,
                      nullptr} {}
    Module(Module const&) = delete;
    Module& operator=(Module const&) = delete;
    Object create() noexcept {
        return Object(PyModule_Create(&definition_));
    }
};
}
