#pragma once
// Value-only projection of Portal's class export grammar for the embedded
// Python sink. Keep using the same .def, signature parser and registrar.
// These images have one positional constructor and one signature per
// method. A richer declaration must add an explicit projection here.
#include <portal/export_core.h>
#include <array>
#include <string_view>
#include <string>
#include "../include/pal_native/transfer.hpp"
#include <type_traits>
#include "python_object.hpp"

namespace portal {
namespace image {
// PyType_FromSpec retains the descriptor definitions for the lifetime of
// the image, while each class object is a distinct owning reference.
template <class Sink, std::size_t N, class... Args> struct Methods {
  std::array<PyMethodDef, N> entries;
  bool publish(PyObject* module, std::string name) noexcept {
    return Sink::template constructor<Args...>(module, entries.data(), ::pal::native_v1::transfer::move(name));
  }
};

template <std::size_t N> consteval bool distinct_methods(const std::array<PyMethodDef, N> methods) {
  for(std::size_t i = 0; i + 1 < N; ++i)
    for(std::size_t j = i + 1; j + 1 < N; ++j)
      if(std::string_view(methods[i].ml_name) == methods[j].ml_name) return false;
  return true;
}
}
#define BEGIN_CLASS(ns, clazz)                                                                                                                                 \
  namespace exports {                                                                                                                                          \
  struct clazz {                                                                                                                                               \
    using native_t = ns::clazz;                                                                                                                                \
    static constexpr auto symbol_name() noexcept { return #clazz; }                                                                                            \
  };                                                                                                                                                           \
  }                                                                                                                                                            \
  template <> struct export_class_registrar<exports::clazz> {                                                                                                  \
    using Native = ns::clazz;
#define DECL_CONSTRUCTOR(...)                                                                                                                                  \
  template <class Sink, std::size_t N> using Table = image::Methods<Sink, N __VA_OPT__(, ) __VA_ARGS__>;                                                       \
  template <class Sink> static auto register_all(PyObject* module, std::string name) {                                                                         \
    static constexpr std::array declaration {
#define BEGIN_MEMBER_CALLABLE_GROUP(name) Sink::template member<&Native::name>(#name,
#define DECL_MEMBER_FUNCTION(...)                                                                                                                              \
  std::type_identity<signature_from_types_t<__VA_ARGS__>> {}
#define END_MEMBER_CALLABLE_GROUP ),
#define END_CLASS                                                                                                                                              \
  PyMethodDef {}                                                                                                                                               \
  }                                                                                                                                                            \
  ;                                                                                                                                                            \
  static_assert(image::distinct_methods(declaration), "Duplicate Portal export");                                                                              \
  static Table<Sink, declaration.size()> methods{declaration};                                                                                                 \
  return methods.publish(module, ::pal::native_v1::transfer::move(name));                                                                                      \
  }                                                                                                                                                            \
  }                                                                                                                                                            \
  ;
#include PORTAL_EXPORT_DEF
#undef END_CLASS
#undef END_MEMBER_CALLABLE_GROUP
#undef DECL_MEMBER_FUNCTION
#undef BEGIN_MEMBER_CALLABLE_GROUP
#undef DECL_CONSTRUCTOR
#undef BEGIN_CLASS
#undef PORTAL_EXPORT_DEF
}
