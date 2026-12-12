#pragma once
// CPython ABI boundary shared by the small, separately loaded Portal images.
// Only the Python backend translates exceptions here.
namespace {
using Backend = portal::py_backend;
struct State {
  Backend::export_context_t* context;
};
int traverse(PyObject* module, visitproc visit, void* arg) {
  auto* state = static_cast<State*>(PyModule_GetState(module));
  return state && state->context ? state->context->traverse(visit, arg) : 0;
}
void release(void* raw) {
  auto* state = static_cast<State*>(PyModule_GetState(static_cast<PyObject*>(raw)));
  if(state) delete std::exchange(state->context, nullptr);
}
template <class Register> PyObject* create_portal_image(PyModuleDef* definition, Register declare) {
  auto* object = PyModule_Create(definition);
  if(!object) return nullptr;
  auto* state = static_cast<State*>(PyModule_GetState(object));
  if(!state) {
    Py_DECREF(object);
    PyErr_SetString(PyExc_RuntimeError, "Portal module state unavailable");
    return nullptr;
  }
  // Portal's Python backend translates CPython failures via python_error.
  // No exception may cross the interpreter ABI.
  try {
    Backend::module_t module(object, Backend::ref_policy::borrowed);
    state->context = new Backend::export_context_t(module);
    if(declare(*state->context, module)) return object;
  } catch(Backend::python_error const& error) { error.restore(); } catch(std::bad_alloc const&) {
    PyErr_NoMemory();
  } catch(...) { PyErr_SetString(PyExc_RuntimeError, "Portal export failed"); }
  Py_DECREF(object);
  return nullptr;
}
}
