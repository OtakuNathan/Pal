#pragma once
#include "pal_native/prompt_ir.hpp"
#include <portal/backends/python.h>

namespace pal::native_v1::live::tool_value {
using Ref = ::portal::py_backend::object_ref;
constexpr auto owned = ::portal::py_backend::ref_policy::owned;

inline PyObject* string(std::string_view value) noexcept {
    return PyUnicode_DecodeUTF8(value.data(), static_cast<Py_ssize_t>(value.size()), "strict");
}

// The Facade takes an independent Python value. No PyObject borrows from the sealed IR.
inline PyObject* argument(ir::Json const& value) noexcept {
    using Kind = ir::Json::value_t;
    switch (value.type()) {
    case Kind::null:
        return Py_NewRef(Py_None);
    case Kind::boolean:
        return PyBool_FromLong(value.get<bool>());
    case Kind::number_integer:
        return PyLong_FromLongLong(value.get<ir::Json::number_integer_t>());
    case Kind::number_unsigned:
        return PyLong_FromUnsignedLongLong(value.get<ir::Json::number_unsigned_t>());
    case Kind::number_float:
        return PyFloat_FromDouble(value.get<double>());
    case Kind::string:
        return string(value.get_ref<ir::Json::string_t const&>());
    case Kind::object:
    case Kind::array:
        break;
    default:
        PyErr_SetString(PyExc_ValueError, "invalid native tool argument value");
        return nullptr;
    }
    if (Py_EnterRecursiveCall(" while reading native tool arguments"))
        return nullptr;
    struct LeaveRecursion {
        ~LeaveRecursion() {
            Py_LeaveRecursiveCall();
        }
    } guard;
    if (value.is_object()) {
        Ref result(PyDict_New(), owned);
        if (!result.get())
            return nullptr;
        for (auto it = value.begin(); it != value.end(); ++it) {
            Ref key(string(it.key()), owned);
            if (!key.get())
                return nullptr;
            Ref child(argument(it.value()), owned);
            if (!child.get() || PyDict_SetItem(result.get(), key.get(), child.get()) < 0)
                return nullptr;
        }
        return result.release();
    }
    Ref result(PyList_New(static_cast<Py_ssize_t>(value.size())), owned);
    if (!result.get())
        return nullptr;
    Py_ssize_t index = 0;
    for (auto const& entry : value) {
        auto* child = argument(entry);
        if (!child)
            return nullptr;
        PyList_SET_ITEM(result.get(), index++, child);
    }
    return result.release();
}

inline PyObject* read(ir::ToolCall const* call) noexcept {
    Ref name(string(call->name), owned);
    if (!name.get())
        return nullptr;
    Ref arguments(argument(call->arguments), owned);
    if (!arguments.get())
        return nullptr;
    return PyTuple_Pack(2, name.get(), arguments.get());
}
}
