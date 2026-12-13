#include "artifact_read_binding.hpp"
#include "artifact_write_binding.hpp"
#define PORTAL_EXPORT_DEF "artifact_export.def"
#include "portal/portal.h"
#include <Python.h>
#include "artifact_read_converters.hpp"
#include "artifact_write_converters.hpp"
#include "portal_image.hpp"
namespace {
PyModuleDef definition = {PyModuleDef_HEAD_INIT,
                          "_pal_artifact_metadata",
                          nullptr,
                          0,
                          nullptr,
                          nullptr,
                          nullptr,
                          nullptr,
                          nullptr};
}
PyMODINIT_FUNC PyInit__pal_artifact_metadata() {
    return portal::image::create<portal::exports::ArtifactReadRepository,
                                 portal::exports::ArtifactWriteRepository>(
        &definition, [](PyObject* module) {
            namespace a = pal::native_v1::artifact::read_repository;
            return PyModule_AddIntConstant(module, "ARTIFACT_READ_REPOSITORY_ENABLED",
                                           a::contract_version) == 0 &&
                   PyModule_AddIntConstant(module, "ARTIFACT_WRITE_REPOSITORY_ENABLED",
                                           a::write_contract_version) == 0;
        });
}
