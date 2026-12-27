#pragma once
#include "../include/pal_native/transfer.hpp"
#include "../live/python_receipts.hpp"
#include "portal/import_core.h"
#include <array>
#include <optional>

namespace portal {
// human_queue_import.def has free functions only. Keep Portal's symbol list,
// overload selection, backend and conversion rules. The queue binds the symbol
// to its owning Python callable instead of exporting generic forwarding stubs.
namespace import_symbols {
// clang-format off
#define BEGIN_CALLABLE_GROUP(name) struct name { \
    static constexpr const char* symbol_name() noexcept { return #name; } \
    using overloads_t = type_list<
#define DECL_CALLABLE(...) free_callable<signature_from_types_t<__VA_ARGS__>>,
#define END_CALLABLE_GROUP free_callable<unmatched_callable_t(unmatched_callable_t)>>; };
// clang-format on
#include "human_queue_import.def"
#undef END_CALLABLE_GROUP
#undef DECL_CALLABLE
#undef BEGIN_CALLABLE_GROUP
}

namespace transfer = ::pal::native_v1::transfer;
struct CheckedPython : backend_base<CheckedPython> {
    // Valid only within a synchronous call under the owning thread's GIL.
    struct context_t {
        using backend_t = CheckedPython;
        PyObject* callable{};
        image::Object call(PyObject* const* argv, std::size_t count) const noexcept {
            return image::Object(PyObject_Vectorcall(callable, argv, count, nullptr));
        }
    };
    template <class Symbol> struct Binding {
        using backend_t = CheckedPython;
        image::Object callable;
        void load(const char* module) noexcept {
            auto symbol = CheckedPython::bind<Symbol>(module);
            callable.reset(symbol.callable.release());
        }
        template <class... Args> auto operator()(Args... args) const noexcept {
            context_t call{callable.get()};
            return import_overload_dispatch<typename Symbol::overloads_t>::invoke(
                call, transfer::move(args)...);
        }
    };
    template <class Symbol> static Binding<Symbol> bind(const char* module) noexcept {
        return portal::import_from<Symbol, Binding<Symbol>>(module);
    }
    template <class T> struct converter;
    struct Module {
        image::Object handle;
        image::Object function(const char* name) const noexcept {
            return image::Object(PyObject_GetAttrString(handle.get(), name));
        }
    };
    template <class Symbol, class Context>
    static Context import_from(const char* module, const char* name) noexcept {
        static_assert(std::is_same_v<Context, Binding<Symbol>>);
        if (PyErr_Occurred())
            return {};
        Module owner{image::Object(PyImport_ImportModule(module))};
        if (!owner.handle)
            return {};
        auto function = owner.function(name);
        if (!function)
            return {};
        if (!PyCallable_Check(function.get())) {
            PyErr_SetString(PyExc_RuntimeError, "Portal symbol is not callable");
            return {};
        }
        return {transfer::move(function)};
    }
    template <class Contract, class... Values>
    static auto invoke_contract(context_t ctx, no_receiver_t, Values... values) noexcept {
        return invoke(static_cast<typename Contract::signature_t*>(nullptr), ctx,
                      transfer::move(values)...);
    }

  private:
    template <class R, class... Args>
    static std::optional<R> invoke(R (*)(Args...), context_t ctx,
                                   std::type_identity_t<Args>... values) noexcept {
        static_assert((!std::is_reference_v<Args> && ...));
        if (PyErr_Occurred())
            return {};
        if (!ctx.callable) {
            PyErr_SetString(PyExc_RuntimeError, "Portal callable unavailable");
            return {};
        }
        Arguments<sizeof...(Args)> frame;
        if (!(frame.append(ctx, transfer::move(values)) && ...)) {
            if (!PyErr_Occurred())
                PyErr_SetString(PyExc_TypeError, "Portal argument conversion failed");
            return {};
        }
        return frame.template call<R>(ctx);
    }
    template <std::size_t N> struct Arguments {
        std::array<image::Object, N> owners;
        std::array<PyObject*, N> argv{};
        std::size_t used{};
        template <class T> bool append(context_t ctx, T item) {
            if (used >= N)
                return false;
            owners[used].reset(converter<T>::to(ctx, transfer::move(item)));
            if (!owners[used] || PyErr_Occurred())
                return false;
            argv[used] = owners[used].get();
            ++used;
            return true;
        }
        template <class R> std::optional<R> call(context_t ctx) const noexcept {
            return Response<R>{ctx.call(argv.data(), used)}.decode(ctx);
        }
    };
    template <class R> struct Response {
        image::Object raw;
        std::optional<R> decode(context_t ctx) const noexcept {
            if (!raw)
                return {};
            auto value = converter<R>::from(ctx, raw.get());
            if (!value || PyErr_Occurred()) {
                if (!PyErr_Occurred())
                    PyErr_SetString(PyExc_TypeError, "Portal receipt conversion failed");
                return {};
            }
            return value;
        }
    };
};
template <> struct CheckedPython::converter<int> {
    static PyObject* to(context_t, int value) noexcept {
        return PyLong_FromLong(value);
    }
    static std::optional<int> from(context_t, PyObject* raw) noexcept {
        if (!PyLong_Check(raw))
            return {};
        auto value = PyLong_AsLong(raw);
        if (PyErr_Occurred() || !std::in_range<int>(value))
            return {};
        return static_cast<int>(value);
    }
};
template <> struct CheckedPython::converter<unsigned> {
    static PyObject* to(context_t, unsigned value) noexcept {
        return PyLong_FromUnsignedLong(value);
    }
};
template <> struct CheckedPython::converter<std::string> {
    static PyObject* to(context_t, std::string_view value) noexcept {
        return image::Codec<std::string>::to(value).release();
    }
    static std::optional<std::string> from(context_t, PyObject* raw) noexcept {
        auto text = image::Codec<std::string>::from(raw);
        if (!text)
            return {};
        return std::exchange(*text, {});
    }
};
}
