#pragma once
#include "../live/python_receipts.hpp"
#include <array>
#include <optional>

namespace portal {
// Value-only Portal backend for human_queue_import.def. Portal selects
// the declared overload. The caller holds the GIL until all refs retire.
struct CheckedPython : backend_base<CheckedPython> {
    struct context_t {
        using backend_t = CheckedPython;
        image::Object callable;
    };
    template <class T> struct converter;

    template <class Symbol, class Context>
    static Context import_from(const char* module, const char* name) noexcept {
        if (PyErr_Occurred())
            return {};
        image::Object owner(PyImport_ImportModule(module));
        if (!owner)
            return {};
        image::Object function(PyObject_GetAttrString(owner.get(), name));
        if (!function)
            return {};
        if (!PyCallable_Check(function.get())) {
            PyErr_SetString(PyExc_TypeError, "Portal symbol is not callable");
            return {};
        }
        return {std::move(function)};
    }

    template <class Contract, class... Values>
    static auto invoke_contract(context_t& ctx, no_receiver_t, Values... values) noexcept {
        return invoke(static_cast<typename Contract::signature_t*>(nullptr), ctx,
                      std::move(values)...);
    }

  private:
    template <class R, class... Args>
    static std::optional<R> invoke(R (*)(Args...), context_t& ctx,
                                   std::type_identity_t<Args>... values) noexcept {
        static_assert((!std::is_reference_v<Args> && ...));
        if (PyErr_Occurred())
            return {};
        if (!ctx.callable) {
            PyErr_SetString(PyExc_RuntimeError, "Portal callable unavailable");
            return {};
        }
        std::array<image::Object, sizeof...(Args)> owners;
        std::array<PyObject*, sizeof...(Args)> argv;
        std::size_t i = 0;
        auto append = [&](auto item) {
            owners[i].reset(converter<decltype(item)>::to(ctx, std::move(item)));
            if (!owners[i] || PyErr_Occurred())
                return false;
            argv[i] = owners[i].get();
            ++i;
            return true;
        };
        if (!(append(std::move(values)) && ...)) {
            if (!PyErr_Occurred())
                PyErr_SetString(PyExc_TypeError, "Portal argument conversion failed");
            return {};
        }
        image::Object raw(
            PyObject_Vectorcall(ctx.callable.get(), argv.data(), argv.size(), nullptr));
        if (!raw)
            return {};
        auto value = converter<R>::from(ctx, raw.get());
        if (!value || PyErr_Occurred()) {
            if (!PyErr_Occurred())
                PyErr_SetString(PyExc_TypeError, "Portal receipt conversion failed");
            return {};
        }
        return std::move(*value);
    }
};
template <> struct CheckedPython::converter<int> {
    static PyObject* to(context_t&, int value) noexcept {
        return PyLong_FromLong(value);
    }
    static optional<int> from(context_t&, PyObject* raw) noexcept {
        if (!PyLong_Check(raw))
            return {};
        auto value = PyLong_AsLong(raw);
        if (PyErr_Occurred() || !std::in_range<int>(value))
            return {};
        return static_cast<int>(value);
    }
};
template <> struct CheckedPython::converter<unsigned> {
    static PyObject* to(context_t&, unsigned value) noexcept {
        return PyLong_FromUnsignedLong(value);
    }
};
template <> struct CheckedPython::converter<std::string> {
    static PyObject* to(context_t&, std::string value) noexcept {
        return image::Codec<std::string>::to(value).release();
    }
    static optional<std::string> from(context_t&, PyObject* raw) noexcept {
        return image::Codec<std::string>::from(raw);
    }
};
}
