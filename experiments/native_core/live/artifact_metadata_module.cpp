#include "artifact_read_binding.hpp"
#include "artifact_write_binding.hpp"
#define PORTAL_EXPORT_DEF "artifact_export.def"
#include "portal/portal.h"
#include "portal/backends/python.h"
#include "history_py_checked.hpp"
#include "artifact_read_converters.hpp"
#include "artifact_write_converters.hpp"
#include "portal_image.hpp"
namespace {
PyModuleDef definition = {PyModuleDef_HEAD_INIT, "_pal_artifact_metadata", nullptr, sizeof(State), nullptr, nullptr, traverse, nullptr, release};
}
PyMODINIT_FUNC PyInit__pal_artifact_metadata() {
  return create_portal_image(&definition, [](Backend::export_context_t& context, Backend::module_t& module) {
    portal::exports::ArtifactReadRepository::register_all(context, module);
    portal::exports::ArtifactWriteRepository::register_all(context, module);
    namespace a = pal::native_v1::artifact::read_repository;
    return PyModule_AddIntConstant(module.get(), "ARTIFACT_READ_REPOSITORY_ENABLED", a::contract_version) == 0 &&
           PyModule_AddIntConstant(module.get(), "ARTIFACT_WRITE_REPOSITORY_ENABLED", a::write_contract_version) == 0;
  });
}
