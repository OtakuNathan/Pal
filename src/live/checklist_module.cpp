#include "checklist_binding.hpp"
#define PORTAL_EXPORT_DEF "checklist_export.def"
#include "portal_value_export.hpp"
#include "portal_image.hpp"

namespace portal::image {
namespace c = ::pal::native_v1::checklist;
template <> struct Codec<std::vector<c::ProposedItem>> {
    static optional<std::vector<c::ProposedItem>> from(PyObject* rows) noexcept {
        if (!PyTuple_CheckExact(rows))
            return {};
        std::vector<c::ProposedItem> plan;
        for (Py_ssize_t i = 0; i < PyTuple_Size(rows); ++i) {
            auto* row = PyTuple_GetItem(rows, i);
            if (!PyTuple_CheckExact(row) || PyTuple_Size(row) != 2)
                return {};
            auto text = Codec<std::string>::from(PyTuple_GetItem(row, 0));
            auto status = Codec<std::string>::from(PyTuple_GetItem(row, 1));
            if (!text || !status)
                return {};
            plan.push_back({std::exchange(*text, {}), std::exchange(*status, {})});
        }
        return plan;
    }
};
inline Object encode(bool value) noexcept {
    return Object(PyBool_FromLong(value));
}
inline Object encode(c::Snapshot value) noexcept {
    auto count = value.plan.size();
    auto rows = sequence(count, [plan = std::exchange(value.plan, {})](std::size_t i) mutable {
        return receipt(std::exchange(plan[i].step, {}), std::string(c::spelling(plan[i].status)));
    });
    return receipt(transfer::move(rows), value.done, std::exchange(value.markdown, {}),
                   encode(value.active));
}
inline Object encode(std::optional<c::Snapshot> value) noexcept {
    return value ? encode(*transfer::move(value)) : Object(Py_BuildValue(""));
}
inline Object encode(c::Marked value) noexcept {
    return receipt(encode(value.changed), encode(value.found), encode(value.cleared),
                   encode(std::exchange(value.snapshot, {})));
}
template <class T> struct Codec<std::variant<T, c::Failure>> {
    static Object to(c::Outcome<T> value) noexcept {
        if (auto* fault = std::get_if<c::Failure>(&value))
            return receipt(static_cast<int>(fault->code) + 1, fault->index,
                           Object(Py_BuildValue("")));
        return receipt(0, 0, encode(std::get<T>(transfer::move(value))));
    }
};
}
namespace {
portal::image::Module definition{"_pal_checklist", nullptr, 0};
}
PyMODINIT_FUNC PyInit__pal_checklist() {
    return portal::image::create<portal::exports::ResidentChecklist>(
        definition.create(), [](PyObject* module) {
            return PyModule_AddIntConstant(module, "CHECKLIST_CURSOR_VERSION", 1) == 0;
        });
}
