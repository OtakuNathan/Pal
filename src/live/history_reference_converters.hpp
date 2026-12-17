#pragma once
namespace portal {
namespace history_reference_py_detail {
using Pin = ::pal::native_v1::history::ToolReferencePin;
inline constexpr char name[] = "pal.native.tool_references.v1";
inline void destroy(PyObject* object) noexcept {
    auto* pin = static_cast<Pin*>(PyCapsule_GetPointer(object, name));
    if (pin)
        delete pin;
    else
        PyErr_Clear();
}
}
template <> struct py_backend::converter<::pal::native_v1::history::ToolReferencePin> {
    static optional<::pal::native_v1::history::ToolReferencePin> from(context_t&, PyObject* value) {
        using namespace history_reference_py_detail;
        if (!PyCapsule_IsValid(value, name))
            return {};
        auto* pin = static_cast<Pin*>(PyCapsule_GetPointer(value, name));
        if (!pin || !pin->value)
            return {};
        return *pin;
    }
    static PyObject* to(context_t&, ::pal::native_v1::history::ToolReferencePin value) {
        using namespace history_reference_py_detail;
        if (!value.value)
            return Py_NewRef(Py_None);
        auto pin = std::unique_ptr<Pin>(new (std::nothrow) Pin(std::move(value)));
        if (!pin)
            return PyErr_NoMemory();
        auto* object = PyCapsule_New(pin.get(), name, destroy);
        if (object)
            (void)pin.release();
        return object;
    }
};
}
