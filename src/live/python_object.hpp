#pragma once
#include "abi/cpython/descriptor.hpp"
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
// PyCFunction_New retains self on success. A creation failure unwinds
// the capsule or the original native owner under the GIL.
template <PyMethodDef const* Method, class T>
Object bind(std::unique_ptr<T> owner, const char* label, PyCapsule_Destructor release) noexcept {
    if (!owner)
        return Object(PyErr_NoMemory());
    auto* raw = owner.release();
    auto* capsule = PyCapsule_New(raw, label, release);
    if (!capsule) {
        std::unique_ptr<T> reclaim(raw);
        return {};
    }
    Object retained(capsule);
    return Object(abi::bind<Method>(capsule));
}
// The returned credit is independent of the borrowed object, including
// the process-level None sentinel.
inline Object retain(PyObject* borrowed) noexcept {
    return Object(Py_NewRef(borrowed));
}
inline Object none() noexcept {
    return Object(abi::owned_none());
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

template <Module const* Manifest> Object instantiate() noexcept {
    return Object(abi::instantiate<Manifest>());
}
}
