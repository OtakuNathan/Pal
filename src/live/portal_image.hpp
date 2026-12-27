#pragma once
// Small CPython sink for Portal's generated class registrar. Only positional
// constructors and single-signature value methods occur in these images.
// No Python object is retained in native storage or a static method table.
#include "python_receipts.hpp"
#include "../include/pal_native/storage/owner.hpp"
#include "../include/pal_native/interop/posix/python_slot.hpp"
#include <functional>
#include <tuple>
#include <optional>
#include <type_traits>

namespace portal::image {
inline void conversion_error(const char* message) noexcept {
    if (!PyErr_Occurred() || PyErr_ExceptionMatches(PyExc_OverflowError) ||
        PyErr_ExceptionMatches(PyExc_UnicodeEncodeError))
        PyErr_SetString(PyExc_TypeError, message);
}

namespace transfer = ::pal::native_v1::transfer;
template <class T> optional<T> argument(PyObject* args, Py_ssize_t index, bool* valid) noexcept {
    if (!*valid)
        return {};
    auto field = Codec<T>::from(PyTuple_GetItem(args, index));
    *valid = bool(field);
    return field;
}
template <class... Args, class Invoke>
bool unpack(PyObject* args, bool constructor, Invoke invoke) noexcept {
    if (PyTuple_Size(args) != static_cast<Py_ssize_t>(sizeof...(Args))) {
        PyErr_SetString(PyExc_TypeError, constructor
                                             ? "portal Python constructor received wrong arity"
                                             : "portal Python callback received wrong arity");
        return false;
    }
    bool valid = true;
    Py_ssize_t i = 0;
    // List initialization guarantees left-to-right conversion and stops at the first error.
    std::tuple<optional<Args>...> values{argument<Args>(args, i++, &valid)...};
    if (!valid) {
        conversion_error(constructor ? "portal export constructor argument conversion failed"
                                     : "portal export member argument conversion failed");
        return false;
    }
    std::apply([call = transfer::move(invoke)](
                   auto... item) mutable { call(std::exchange(*item, {})...); },
               transfer::move(values));
    return true;
}

// A generic Python allocation zeroes the receiver slot. CPython exclusively
// owns one native object from successful init through tp_dealloc. An
// uninitialized instance, including one from __new__, has no receiver.
template <class Native> struct Instance : PyObject {
    Native* receiver;
    static void destroy(PyObject* raw) noexcept {
        auto* self = static_cast<Instance*>(raw);
        {
            std::unique_ptr<Native> reclaim(std::exchange(self->receiver, nullptr));
        }
        auto* type = Py_TYPE(raw);
        type->tp_free(raw);
        Py_DecRef(&type->ob_base.ob_base);
    }
    template <class... Args>
    static int init(PyObject* raw, PyObject* args, PyObject* keywords) noexcept {
        auto* self = static_cast<Instance*>(raw);
        if (self->receiver) {
            PyErr_SetString(PyExc_RuntimeError,
                            "portal Python export object is already initialized");
            return -1;
        }
        if (keywords && PyDict_Size(keywords)) {
            PyErr_SetString(PyExc_TypeError,
                            "portal Python constructor does not accept keyword arguments");
            return -1;
        }
        if (!unpack<Args...>(args, true, [self](Args... values) {
                auto owner =
                    ::pal::native_v1::storage::try_owner<Native>(transfer::move(values)...);
                if (!owner) {
                    PyErr_NoMemory();
                    return;
                }
                self->receiver = owner.release();
            }))
            return -1;
        return self->receiver ? 0 : -1;
    }
};
template <class Native, auto Fn, class Signature> struct Method;
template <class Native, auto Fn, class R, class... Args> struct Method<Native, Fn, R(Args...)> {
    static PyObject* call(PyObject* raw, PyObject* args) noexcept {
        auto* self = static_cast<Instance<Native>*>(raw);
        if (!self->receiver) {
            PyErr_SetString(PyExc_RuntimeError, "portal export object has no proxy receiver");
            return nullptr;
        }
        Object result;
        if (!unpack<Args...>(args, false, [self, out = &result](Args... values) {
                auto value = std::invoke(Fn, self->receiver, transfer::move(values)...);
                static_assert(std::is_same_v<decltype(value), R>);
                out->reset(Codec<R>::to(transfer::move(value)).release());
            }))
            return nullptr;
        return result.release();
    }
};
struct HeapType {
    std::string name;
    PyType_Slot slots[5];
    PyType_Spec spec;
    Object create() noexcept {
        return Object(PyType_FromSpec(&spec));
    }
};
template <class Class> struct Registration {
    using Native = typename Class::native_t;
    using Box = Instance<Native>;
    static_assert(alignof(Box) <= alignof(std::max_align_t));
    template <class... Args>
    static bool constructor(PyObject* module, PyMethodDef* methods, std::string name) noexcept {
        using ::pal::native_v1::interop::python_slot;
        HeapType type{transfer::move(name),
                      {python_slot<Py_tp_dealloc>(Box::destroy),
                       python_slot<Py_tp_new>(PyType_GenericNew),
                       python_slot<Py_tp_init>(Box::template init<Args...>),
                       {Py_tp_methods, methods},
                       {}},
                      {}};
        type.spec.name = type.name.c_str();
        type.spec.basicsize = static_cast<int>(sizeof(Box));
        type.spec.flags = Py_TPFLAGS_DEFAULT | Py_TPFLAGS_BASETYPE;
        type.spec.slots = type.slots;
        auto created = type.create();
        return created && PyModule_AddObjectRef(module, Class::symbol_name(), created.get()) == 0;
    }
    template <auto Fn, class Signature>
    static constexpr PyMethodDef member(const char* symbol,
                                        std::type_identity<Signature>) noexcept {
        return {symbol, Method<Native, Fn, Signature>::call, METH_VARARGS, nullptr};
    }
    static bool publish(PyObject* module, const char* module_name) noexcept {
        return export_class_registrar<Class>::template register_all<Registration>(
            module, std::string(module_name) + "." + Class::symbol_name());
    }
};
template <class... Classes, class Declare>
PyObject* create(Object module, Declare declare) noexcept {
    if (!module)
        return nullptr;
    auto* name = PyModule_GetName(module.get());
    if (!name || !(Registration<Classes>::publish(module.get(), name) && ...) ||
        !declare(module.get()))
        return nullptr;
    return module.release();
}
}
