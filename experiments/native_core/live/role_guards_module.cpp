// CPython/Portal export boundary for the two Manager guards. No resident,
// model or tool execution symbols are exported by this image.
#include "role_checkpoint_auth_binding.hpp"
#include "role_memory_source_binding.hpp"
#define PORTAL_EXPORT_DEF "role_guards_export.def"
#include "portal/portal.h"
#include "portal/backends/python.h"
#include "history_py_checked.hpp"
#include "role_checkpoint_auth_converters.hpp"
#include "role_memory_source_converters.hpp"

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
PyModuleDef definition = {PyModuleDef_HEAD_INIT, "_pal_bunshin_guards", nullptr, sizeof(State), nullptr, nullptr, traverse, nullptr, release};
}
PyMODINIT_FUNC PyInit__pal_bunshin_guards() {
  auto* object = PyModule_Create(&definition);
  if(!object) return nullptr;
  auto* state = static_cast<State*>(PyModule_GetState(object));
  if(!state) {
    Py_DECREF(object);
    PyErr_SetString(PyExc_RuntimeError, "Manager guard module state unavailable");
    return nullptr;
  }
  // Portal's Python backend translates CPython failures via python_error.
  // No exception may cross the interpreter ABI.
  try {
    Backend::module_t module(object, Backend::ref_policy::borrowed);
    state->context = new Backend::export_context_t(module);
    portal::exports::RoleCheckpointAuthentication::register_all(*state->context, module);
    portal::exports::RoleMemorySourceValidation::register_all(*state->context, module);
    namespace h = pal::native_v1::history;
    if(PyModule_AddIntConstant(object, "ROLE_CHECKPOINT_AUTH_ENABLED", h::role_checkpoint_auth::contract_version) == 0 &&
       PyModule_AddIntConstant(object, "ROLE_MEMORY_SOURCE_ENABLED", h::role_memory_source::contract_version) == 0)
      return object;
  } catch(Backend::python_error const& error) { error.restore(); } catch(std::bad_alloc const&) {
    PyErr_NoMemory();
  } catch(...) { PyErr_SetString(PyExc_RuntimeError, "Manager guard export failed"); }
  Py_DECREF(object);
  return nullptr;
}
