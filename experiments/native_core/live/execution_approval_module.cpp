#include "../execution/approval.hpp"
namespace portal::pal_live {
class ExecutionApproval {
  ::pal::native_v1::execution::Approval permit_;

public:
  ExecutionApproval(std::string operation, std::string prompt, double expires) noexcept : permit_(std::move(operation), std::move(prompt), expires) {}
  std::string identity() noexcept { return permit_.identity(); }
  double remaining() noexcept { return permit_.remaining(); }
  double expires_at() noexcept { return permit_.expires_at(); }
  unsigned settle(std::string id, std::string operation, std::string prompt, unsigned decision) noexcept {
    using ::pal::native_v1::execution::Consent;
    auto value = decision <= static_cast<unsigned>(Consent::cancelled) ? static_cast<Consent>(decision) : Consent::unavailable;
    return static_cast<unsigned>(permit_.settle(std::move(id), std::move(operation), std::move(prompt), value));
  }
};
}
#define PORTAL_EXPORT_DEF "execution_approval_export.def"
#include "portal/portal.h"
#include <Python.h>
#include "portal_image.hpp"
namespace portal::image {
template <> struct Codec<double> {
  static optional<double> from(PyObject* object) noexcept {
    if(!PyFloat_CheckExact(object)) return {};
    return PyFloat_AS_DOUBLE(object);
  }
  static Object to(double value) noexcept { return Object{PyFloat_FromDouble(value)}; }
};
}
namespace {
PyModuleDef definition = {PyModuleDef_HEAD_INIT, "_pal_execution_approval", nullptr, 0, nullptr, nullptr, nullptr, nullptr, nullptr};
}
PyMODINIT_FUNC PyInit__pal_execution_approval() {
  return portal::image::create<portal::exports::ExecutionApproval>(
      &definition, [](PyObject* module) { return PyModule_AddIntConstant(module, "EXECUTION_APPROVAL_VERSION", 2) == 0; });
}
