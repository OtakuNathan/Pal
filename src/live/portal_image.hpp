#pragma once
// Small CPython sink for Portal's generated class registrar. Only positional
// constructors and single-signature value methods occur in these images.
// No Python object is retained in native storage or a static method table.
#include "python_receipts.hpp"
#include <new>
#include <type_traits>

namespace portal::image {
inline void conversion_error(const char* message) noexcept {
    if (!PyErr_Occurred() || PyErr_ExceptionMatches(PyExc_OverflowError) ||
        PyErr_ExceptionMatches(PyExc_UnicodeEncodeError))
        PyErr_SetString(PyExc_TypeError, message);
}

template <class... Args, class Invoke>
bool unpack(PyObject* args, bool constructor, Invoke invoke) noexcept {
    if (PyTuple_GET_SIZE(args) != sizeof...(Args)) {
        PyErr_SetString(PyExc_TypeError, constructor
                                             ? "portal Python constructor received wrong arity"
                                             : "portal Python callback received wrong arity");
        return false;
    }
    std::tuple<optional<Args>...> values;
    auto decode = [&]<std::size_t... I>(std::index_sequence<I...>) {
        return (... && static_cast<bool>(std::get<I>(values) =
                                             Codec<Args>::from(PyTuple_GET_ITEM(args, I))));
    };
    if (!decode(std::index_sequence_for<Args...>{})) {
        conversion_error(constructor ? "portal export constructor argument conversion failed"
                                     : "portal export member argument conversion failed");
        return false;
    }
    std::apply([&](auto&... item) { invoke(std::move(*item)...); }, values);
    return true;
}

template <class Class> struct Instance {
    PyObject_HEAD bool initialized;
    alignas(Class) unsigned char storage[sizeof(Class)];
    Class* receiver() noexcept {
        return std::launder(reinterpret_cast<Class*>(storage));
    }
    static void destroy(PyObject* raw) noexcept {
        auto* self = reinterpret_cast<Instance*>(raw);
        if (self->initialized)
            std::destroy_at(self->receiver());
        auto* type = Py_TYPE(raw);
        type->tp_free(raw);
        Py_DECREF(type);
    }
    template <class... Args>
    static int init(PyObject* raw, PyObject* args, PyObject* keywords) noexcept {
        auto* self = reinterpret_cast<Instance*>(raw);
        if (self->initialized) {
            PyErr_SetString(PyExc_RuntimeError,
                            "portal Python export object is already initialized");
            return -1;
        }
        if (keywords && PyDict_Size(keywords)) {
            PyErr_SetString(PyExc_TypeError,
                            "portal Python constructor does not accept keyword arguments");
            return -1;
        }
        return unpack<Args...>(args, true,
                               [&](Args... values) {
                                   ::new (self->storage) Class(std::move(values)...);
                                   self->initialized = true;
                               })
                   ? 0
                   : -1;
    }
};

template <class Class, class Fn, class Signature> struct Method;
template <class Class, class Fn, class R, class... Args> struct Method<Class, Fn, R(Args...)> {
    static PyObject* call(PyObject* raw, PyObject* args) noexcept {
        auto* self = reinterpret_cast<Instance<Class>*>(raw);
        if (!self->initialized) {
            PyErr_SetString(PyExc_RuntimeError, "portal export object has no proxy receiver");
            return nullptr;
        }
        Object result;
        if (!unpack<Args...>(args, false, [&](Args... values) {
                auto value = Fn{}(*self->receiver(), std::move(values)...);
                static_assert(std::is_same_v<decltype(value), R>);
                result = Codec<R>::to(std::move(value));
            }))
            return nullptr;
        return result.release();
    }
};

template <class Class> struct Registration {
    using Box = Instance<Class>;
    static_assert(alignof(Box) <= alignof(std::max_align_t));
    Object type;
    template <class... Args> void constructor() noexcept {
        if (type || PyErr_Occurred()) {
            if (type)
                PyErr_SetString(PyExc_TypeError, "Portal image requires a single constructor");
            type.reset();
            return;
        }
        PyType_Slot slots[] = {{Py_tp_dealloc, reinterpret_cast<void*>(Box::destroy)},
                               {Py_tp_new, reinterpret_cast<void*>(PyType_GenericNew)},
                               {Py_tp_init, reinterpret_cast<void*>(Box::template init<Args...>)},
                               {0, nullptr}};
        PyType_Spec spec = {name.c_str(), static_cast<int>(sizeof(Box)), 0,
                            Py_TPFLAGS_DEFAULT | Py_TPFLAGS_BASETYPE, slots};
        type.reset(PyType_FromSpec(&spec));
    }
    template <class Signature, class Fn> void member(const char* symbol, Fn) noexcept {
        static_assert(std::is_empty_v<Fn>);
        if (!type)
            return;
        if (PyDict_GetItemString(reinterpret_cast<PyTypeObject*>(type.get())->tp_dict, symbol)) {
            PyErr_SetString(PyExc_TypeError, "Portal image requires a single method signature");
            type.reset();
            return;
        }
        static PyMethodDef definition{symbol, Method<Class, Fn, Signature>::call, METH_VARARGS,
                                      nullptr};
        Object method(PyDescr_NewMethod(reinterpret_cast<PyTypeObject*>(type.get()), &definition));
        if (!method || PyObject_SetAttrString(type.get(), symbol, method.get()) < 0)
            type.reset();
    }
    std::string name;
    static bool publish(PyObject* module, const char* module_name) noexcept {
        Registration target{{}, std::string(module_name) + "." + Class::symbol_name()};
        export_class_registrar<Class>::register_all(target);
        return target.type &&
               PyModule_AddObjectRef(module, Class::symbol_name(), target.type.get()) == 0;
    }
};
template <class... Classes, class Declare>
PyObject* create(PyModuleDef* definition, Declare declare) noexcept {
    Object module(PyModule_Create(definition));
    if (!module || !(Registration<Classes>::publish(module.get(), definition->m_name) && ...) ||
        !declare(module.get()))
        return nullptr;
    return module.release();
}
}
