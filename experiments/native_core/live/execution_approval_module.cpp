#include "../execution/approval.hpp"
namespace portal::pal_live {
class ExecutionApproval {
  ::pal::native_v1::execution::Approval permit_;

public:
  ExecutionApproval(std::string id, std::string binding, unsigned ttl) noexcept : permit_(std::move(id), std::move(binding), ttl) {}
  unsigned settle(std::string id, std::string binding, unsigned decision) noexcept {
    using ::pal::native_v1::execution::Consent;
    auto value = decision <= static_cast<unsigned>(Consent::cancelled) ? static_cast<Consent>(decision) : Consent::unavailable;
    return static_cast<unsigned>(permit_.settle(std::move(id), std::move(binding), value));
  }
};
}
#define PORTAL_EXPORT_DEF "execution_approval_export.def"
#include "portal/portal.h"
#include <Python.h>
#include "portal_image.hpp"
namespace {
PyModuleDef definition = {PyModuleDef_HEAD_INIT, "_pal_execution_approval", nullptr, 0, nullptr, nullptr, nullptr, nullptr, nullptr};
}
PyMODINIT_FUNC PyInit__pal_execution_approval() {
  return portal::image::create<portal::exports::ExecutionApproval>(
      &definition, [](PyObject* module) { return PyModule_AddIntConstant(module, "EXECUTION_APPROVAL_VERSION", 1) == 0; });
}
