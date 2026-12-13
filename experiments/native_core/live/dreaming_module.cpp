#define PY_SSIZE_T_CLEAN
#include <Python.h>
#include "../plugins/dreaming_image.hpp"
#include <dlfcn.h>
#include <memory>
#include <sys/stat.h>
namespace {
using namespace pal::native_v1::dreaming;
constexpr auto tag = "pal.dreaming.v1";
struct Mount {
  void* handle{};
  Contract contract{};
  // The bound capsule pins Mount. Count physical calls under the GIL so a
  // concurrent release cannot unload the code while SQLite runs without it.
  std::size_t calls{};
  Mount() = default;
  Mount(Mount const&) = delete;
  Mount& operator=(Mount const&) = delete;
  bool close() noexcept {
    if(handle && dlclose(handle)) return false;
    handle = nullptr;
    contract = {};
    return true;
  }
  ~Mount() {
    if(!close()) {
      PyErr_SetString(PyExc_RuntimeError, "Dreaming image release failed");
      PyErr_WriteUnraisable(nullptr);
    }
  }
};
void release(PyObject* capsule) noexcept { delete static_cast<Mount*>(PyCapsule_GetPointer(capsule, tag)); }
PyObject* dispatch(PyObject* capsule, PyObject* args) noexcept {
  auto* mount = static_cast<Mount*>(PyCapsule_GetPointer(capsule, tag));
  if(!mount) return nullptr;
  int action{};
  char const* body{};
  Py_ssize_t length{};
  if(!PyArg_ParseTuple(args, "is#", &action, &body, &length)) return nullptr;
  if(action == 0) {
    if(mount->calls) {
      PyErr_SetString(PyExc_RuntimeError, "Dreaming generation busy");
      return nullptr;
    }
    if(!mount->close()) {
      PyErr_SetString(PyExc_RuntimeError, "Dreaming unload failed");
      return nullptr;
    }
    Py_RETURN_NONE;
  }
  if(!mount->handle) {
    PyErr_SetString(PyExc_RuntimeError, "Dreaming generation retired");
    return nullptr;
  }
  auto request = std::string(body, length);
  auto invoke = mount->contract.invoke;
  ++mount->calls;
  auto* thread = PyEval_SaveThread();
  auto result = invoke(static_cast<Action>(action), std::move(request));
  PyEval_RestoreThread(thread);
  --mount->calls;
  if(result.status != Status::ok) {
    PyErr_SetString(result.status == Status::invalid ? PyExc_ValueError : PyExc_RuntimeError, result.text.c_str());
    return nullptr;
  }
  return PyUnicode_FromStringAndSize(result.text.data(), result.text.size());
}
PyObject* open_image(PyObject*, PyObject*) noexcept {
  Dl_info source{};
  if(!dladdr(reinterpret_cast<void*>(&open_image), &source) || !source.dli_fname) {
    PyErr_SetString(PyExc_ImportError, "Missing Dreaming bundle");
    return nullptr;
  }
  std::string path = source.dli_fname;
  path.resize(path.rfind('/') + 1);
  path += "dreaming.so";
  struct stat info{};
  auto owner = std::make_unique<Mount>();
  if(path.front() != '/' || lstat(path.c_str(), &info) || !S_ISREG(info.st_mode) || !(owner->handle = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL))) {
    PyErr_SetString(PyExc_ImportError, "Missing Dreaming image");
    return nullptr;
  }
  auto entry = reinterpret_cast<Entry>(dlsym(owner->handle, "pal_dreaming_v1"));
  Dl_info loaded{};
  auto* table = entry && dladdr(reinterpret_cast<void*>(entry), &loaded) && loaded.dli_fname && path == loaded.dli_fname ? entry() : nullptr;
  if(!table || table->version != 1 || table->size != sizeof(Contract) || !table->invoke) {
    PyErr_SetString(PyExc_ImportError, "Incompatible Dreaming image");
    return nullptr;
  }
  owner->contract = *table;
  auto* capsule = PyCapsule_New(owner.get(), tag, release);
  if(!capsule) return nullptr;
  owner.release();
  static PyMethodDef invoke{"invoke", dispatch, METH_VARARGS, nullptr};
  auto* fn = PyCFunction_New(&invoke, capsule);
  Py_DECREF(capsule);
  return fn;
}
PyMethodDef methods[] = {{"open_image", open_image, METH_NOARGS, nullptr}, {nullptr, nullptr, 0, nullptr}};
PyModuleDef module = {PyModuleDef_HEAD_INIT, "_pal_dreaming", nullptr, -1, methods, nullptr, nullptr, nullptr, nullptr};
}
PyMODINIT_FUNC PyInit__pal_dreaming() { return PyModule_Create(&module); }
