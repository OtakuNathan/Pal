// CPython/Portal export boundary for the two Manager guards. No resident,
// model or tool execution symbols are exported by this image.
#include "role_checkpoint_auth_binding.hpp"
#include "role_memory_source_binding.hpp"
#define PORTAL_EXPORT_DEF "role_guards_export.def"
#include "portal/portal.h"
#include <Python.h>
#include "role_checkpoint_auth_converters.hpp"
#include "role_memory_source_converters.hpp"

#include "portal_image.hpp"
namespace {
PyModuleDef definition = {PyModuleDef_HEAD_INIT,
                          "_pal_bunshin_guards",
                          nullptr,
                          0,
                          nullptr,
                          nullptr,
                          nullptr,
                          nullptr,
                          nullptr};
}
PyMODINIT_FUNC PyInit__pal_bunshin_guards() {
    return portal::image::create<portal::exports::RoleCheckpointAuthentication,
                                 portal::exports::RoleMemorySourceValidation>(
        &definition, [](PyObject* module) {
            namespace h = pal::native_v1::history;
            return PyModule_AddIntConstant(module, "ROLE_CHECKPOINT_AUTH_ENABLED",
                                           h::role_checkpoint_auth::contract_version) == 0 &&
                   PyModule_AddIntConstant(module, "ROLE_MEMORY_SOURCE_ENABLED",
                                           h::role_memory_source::contract_version) == 0;
        });
}
