#include "../execution/approval.hpp"
namespace portal::pal_live {
class ExecutionApproval {
    ::pal::native_v1::execution::Approval permit_;

  public:
    explicit ExecutionApproval(std::string operation) noexcept
        : permit_(::pal::native_v1::transfer::move(operation)) {}
    unsigned issue(std::string prompt, double deadline) noexcept {
        return static_cast<unsigned>(
            permit_.issue(::pal::native_v1::transfer::move(prompt), deadline));
    }
    unsigned issue_open(std::string prompt) noexcept {
        return static_cast<unsigned>(
            permit_.issue(::pal::native_v1::transfer::move(prompt), std::nullopt));
    }
    unsigned close() noexcept {
        return permit_.close();
    }
    unsigned retired() noexcept {
        return permit_.retired();
    }
    std::string identity() noexcept {
        return permit_.identity();
    }
    double remaining() noexcept {
        return permit_.remaining();
    }
    double expires_at() noexcept {
        return permit_.expires_at();
    }
    unsigned settle(std::string id, std::string operation, std::string prompt,
                    unsigned decision) noexcept {
        using ::pal::native_v1::execution::Consent;
        auto value = decision <= static_cast<unsigned>(Consent::cancelled)
                         ? static_cast<Consent>(decision)
                         : Consent::unavailable;
        return static_cast<unsigned>(permit_.settle(
            ::pal::native_v1::transfer::move(id), ::pal::native_v1::transfer::move(operation),
            ::pal::native_v1::transfer::move(prompt), value));
    }
};
}
#define PORTAL_EXPORT_DEF "execution_approval_export.def"
#include "portal_value_export.hpp"
#include <Python.h>
#include "portal_image.hpp"
namespace portal::image {
template <> struct Codec<double> {
    static optional<double> from(PyObject* object) noexcept {
        if (!PyFloat_CheckExact(object))
            return {};
        return PyFloat_AS_DOUBLE(object);
    }
    static Object to(double value) noexcept {
        return Object{PyFloat_FromDouble(value)};
    }
};
}
namespace {
const portal::image::Module definition{"_pal_execution_approval", nullptr, 0};
}
PyMODINIT_FUNC PyInit__pal_execution_approval() {
    return portal::image::create<portal::exports::ExecutionApproval>(
        portal::image::instantiate<&definition>(), [](PyObject* module) {
            return PyModule_AddIntConstant(module, "EXECUTION_APPROVAL_VERSION", 4) == 0;
        });
}
