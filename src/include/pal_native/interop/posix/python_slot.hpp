#pragma once
#include <Python.h>
#include <type_traits>
#ifdef PAL_LIMITED_CPP
#include <limited_cpp/unsafe.hpp>
#endif
namespace pal::native_v1::interop {
// CPython's slot ABI stores each function address in a void* on POSIX.
// Keep the slot id and its required C signature together at the boundary.
template <int Id> struct TypeSlot;
template <> struct TypeSlot<Py_tp_dealloc> {
    using Fn = destructor;
};
template <> struct TypeSlot<Py_tp_new> {
    using Fn = newfunc;
};
template <> struct TypeSlot<Py_tp_init> {
    using Fn = initproc;
};
template <int Id> PyType_Slot python_slot(typename TypeSlot<Id>::Fn entry) noexcept {
#ifdef PAL_LIMITED_CPP
    return {Id, lcpp::unsafe_reinterpret_cast<void*>(entry)};
#else
    return {Id, reinterpret_cast<void*>(entry)};
#endif
}
}
