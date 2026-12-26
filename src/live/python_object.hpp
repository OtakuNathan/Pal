#pragma once
#include <Python.h>
#include <memory>

namespace portal::image {
// Own exactly one CPython new reference until an API explicitly steals it.
// Construction and destruction run under the GIL.
struct Decref {
  void operator()(PyObject* value) const noexcept { Py_DECREF(value); }
};
using Object = std::unique_ptr<PyObject, Decref>;

// CPython keeps the module definition for the module lifetime. Place it
// in the exporting image and give each import a new owning reference.
class Module final {
  PyModuleDef definition_;

public:
  constexpr Module(char const* name, PyMethodDef* methods, Py_ssize_t size = -1) noexcept
      : definition_{PyModuleDef_HEAD_INIT, name, nullptr, size, methods, nullptr, nullptr, nullptr, nullptr} {}
  Module(Module const&) = delete;
  Module& operator=(Module const&) = delete;
  Object create() noexcept { return Object(PyModule_Create(&definition_)); }
};
}
