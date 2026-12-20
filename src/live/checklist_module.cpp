#include "checklist_binding.hpp"
#define PORTAL_EXPORT_DEF "checklist_export.def"
#include "portal/portal.h"
#include "portal_image.hpp"

namespace portal::image {
namespace c = ::pal::native_v1::checklist;
template <> struct Codec<std::vector<c::ProposedItem>> {
    static optional<std::vector<c::ProposedItem>> from(PyObject* rows) noexcept {
        if (!PyTuple_CheckExact(rows))
            return {};
        std::vector<c::ProposedItem> plan;
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(rows); ++i) {
            auto* row = PyTuple_GET_ITEM(rows, i);
            if (!PyTuple_CheckExact(row) || PyTuple_GET_SIZE(row) != 2)
                return {};
            auto text = Codec<std::string>::from(PyTuple_GET_ITEM(row, 0));
            auto status = Codec<std::string>::from(PyTuple_GET_ITEM(row, 1));
            if (!text || !status)
                return {};
            plan.push_back({std::move(*text), std::move(*status)});
        }
        return plan;
    }
};
inline Object encode(bool value) noexcept {
    return Object(PyBool_FromLong(value));
}
inline Object encode(c::Snapshot value) noexcept {
    auto rows = sequence(value.plan.size(), [&](std::size_t i) {
        return receipt(std::move(value.plan[i].step),
                       std::string(c::spelling(value.plan[i].status)));
    });
    return receipt(std::move(rows), value.done, std::move(value.markdown), encode(value.active));
}
inline Object encode(std::optional<c::Snapshot> value) noexcept {
    return value ? encode(std::move(*value)) : Object(Py_NewRef(Py_None));
}
inline Object encode(c::Marked value) noexcept {
    return receipt(encode(value.changed), encode(value.found), encode(value.cleared),
                   encode(std::move(value.snapshot)));
}
template <class T> struct Codec<std::variant<T, c::Failure>> {
    static Object to(c::Outcome<T> value) noexcept {
        if (auto* fault = std::get_if<c::Failure>(&value))
            return receipt(static_cast<int>(fault->code) + 1, fault->index,
                           Object(Py_NewRef(Py_None)));
        return receipt(0, 0, encode(std::get<T>(std::move(value))));
    }
};
}
namespace {
PyModuleDef definition = {PyModuleDef_HEAD_INIT,
                          "_pal_checklist",
                          nullptr,
                          0,
                          nullptr,
                          nullptr,
                          nullptr,
                          nullptr,
                          nullptr};
}
PyMODINIT_FUNC PyInit__pal_checklist() {
    return portal::image::create<portal::exports::ResidentChecklist>(
        &definition, [](PyObject* module) {
            return PyModule_AddIntConstant(module, "CHECKLIST_CURSOR_VERSION", 1) == 0;
        });
}
