#pragma once
#include "../include/pal_native/transfer.hpp"
#include "python_object.hpp"
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <tuple>
#include <utility>
#include "portal/optional.h"

namespace portal::image {
// CPython owns the exception indicator. A failed conversion stops the
// current tuple before publishing it or consuming another field.
template <class T> struct Codec;

template <> struct Codec<unsigned> {
    static Object to(unsigned value) noexcept {
        return Object(PyLong_FromUnsignedLong(value));
    }
    static optional<unsigned> from(PyObject* value) noexcept {
        if (!PyLong_Check(value))
            return {};
        auto number = PyLong_AsUnsignedLong(value);
        if (PyErr_Occurred() || number > std::numeric_limits<unsigned>::max())
            return {};
        return static_cast<unsigned>(number);
    }
};
template <> struct Codec<std::string> {
    static optional<std::string> from(PyObject* value) noexcept {
        if (!PyUnicode_Check(value))
            return {};
        Py_ssize_t size = 0;
        auto* bytes = PyUnicode_AsUTF8AndSize(value, &size);
        if (!bytes)
            return {};
        return std::string(bytes, static_cast<std::size_t>(size));
    }
    static Object to(std::string_view text) noexcept {
        if (text.size() > static_cast<std::size_t>(PY_SSIZE_T_MAX)) {
            PyErr_SetString(PyExc_OverflowError, "Portal receipt field too large");
            return {};
        }
        Object result(
            PyUnicode_DecodeUTF8(text.data(), static_cast<Py_ssize_t>(text.size()), "strict"));
        // A failed UTF-8 conversion is a failed export, never an argument miss.
        if (!result && PyErr_ExceptionMatches(PyExc_UnicodeDecodeError))
            PyErr_SetString(PyExc_RuntimeError, "portal Python string conversion failed");
        return result;
    }
};
template <class T>
    requires std::is_integral_v<T>
struct Codec<T> {
    static Object to(T value) noexcept {
        if constexpr (std::is_unsigned_v<T>)
            return Object(PyLong_FromUnsignedLongLong(value));
        else
            return Object(PyLong_FromLongLong(value));
    }
};
template <> struct Codec<Object> {
    static Object to(Object value) noexcept {
        return value;
    }
};
template <class Make> Object sequence(std::size_t count, Make make) noexcept {
    if (count > static_cast<std::size_t>(PY_SSIZE_T_MAX)) {
        PyErr_SetString(PyExc_OverflowError, "Portal receipt sequence too large");
        return {};
    }
    Object tuple(PyTuple_New(static_cast<Py_ssize_t>(count)));
    if (!tuple)
        return {};
    for (std::size_t i = 0; i < count; ++i) {
        auto item = make(i);
        if (!item)
            return {};
        if (PyTuple_SetItem(tuple.get(), static_cast<Py_ssize_t>(i), item.release()) < 0)
            return {};
    }
    return tuple;
}
template <class... Fields> Object receipt(Fields... values) noexcept {
    Object tuple(PyTuple_New(sizeof...(Fields)));
    if (!tuple)
        return {};
    Py_ssize_t index = 0;
    auto append = [target = tuple.get(), cursor = &index](auto item) {
        auto value = Codec<decltype(item)>::to(pal::native_v1::transfer::move(item));
        if (!value)
            return false;
        if (PyTuple_SetItem(target, *cursor, value.release()) < 0)
            return false;
        ++*cursor;
        return true;
    };
    if (!(append(pal::native_v1::transfer::move(values)) && ...))
        return {};
    return tuple;
}
}
