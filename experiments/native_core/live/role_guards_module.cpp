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

#include "portal_image.hpp"
namespace {
PyModuleDef definition = {PyModuleDef_HEAD_INIT, "_pal_bunshin_guards", nullptr, sizeof(State), nullptr, nullptr, traverse, nullptr, release};
}
PyMODINIT_FUNC PyInit__pal_bunshin_guards() {
  return create_portal_image(&definition, [](Backend::export_context_t& context, Backend::module_t& module) {
    portal::exports::RoleCheckpointAuthentication::register_all(context, module);
    portal::exports::RoleMemorySourceValidation::register_all(context, module);
    namespace h = pal::native_v1::history;
    return PyModule_AddIntConstant(module.get(), "ROLE_CHECKPOINT_AUTH_ENABLED", h::role_checkpoint_auth::contract_version) == 0 &&
           PyModule_AddIntConstant(module.get(), "ROLE_MEMORY_SOURCE_ENABLED", h::role_memory_source::contract_version) == 0;
  });
}
