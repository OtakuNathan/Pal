#include "../execution/logical_state.hpp"

namespace portal::pal_live {
namespace logical = ::pal::native_v1::execution::logical;
using Turn = logical::Turn;
using Line = logical::Line;
using ContextResult = logical::Receipt<logical::Context>;
using GrantResult = logical::Receipt<std::optional<logical::Grant>>;
using SnapshotResult = logical::Receipt<std::optional<logical::Snapshot>>;
using Evidence = std::optional<logical::Delivery>;
using Visible = std::optional<std::set<std::string, std::less<>>>;

// One instance per facet lifetime, serialized by its interpreter. No
// callbacks, I/O, global registry or worker handoff during a store operation.
class FileAuthority {
  std::string scope_;
  logical::Store store_;

public:
  explicit FileAuthority(std::string scope) noexcept : scope_(std::move(scope)) {}
  ContextResult begin(std::string input, Turn retention) noexcept {
    if(store_.retired()) return {logical::Code::closed};
    return store_.begin({scope_, std::move(input), retention});
  }
  ContextResult record(Evidence delivery) noexcept {
    if(store_.retired()) return {logical::Code::closed};
    return store_.record({scope_, std::move(delivery)});
  }
  GrantResult grant(std::string file, std::string digest, Visible visible) noexcept {
    if(store_.retired()) return {logical::Code::closed};
    return store_.file_grant({{scope_, std::move(file), std::move(digest)}, std::move(visible)});
  }
  SnapshotResult snapshot(std::string file, std::string digest) noexcept {
    if(store_.retired()) return {logical::Code::closed};
    return store_.file_snapshot({scope_, std::move(file), std::move(digest)});
  }
  unsigned set_snapshot(std::string file, std::string digest, Line lines, bool complete, bool mutation) noexcept {
    if(store_.retired()) return static_cast<unsigned>(logical::Code::closed);
    auto source = mutation ? logical::SnapshotSource::mutation : logical::SnapshotSource::delivery;
    return static_cast<unsigned>(store_.set_snapshot({{scope_, std::move(file), std::move(digest)}, lines, complete, source}).code);
  }
  unsigned invalidate(std::string file) noexcept {
    return static_cast<unsigned>(store_.retired() ? logical::Code::closed : store_.invalidate({scope_, std::move(file)}).code);
  }
  unsigned close() noexcept { return static_cast<unsigned>(store_.close()); }
};
}
#define PORTAL_EXPORT_DEF "execution_logical_export.def"
#include "portal/portal.h"
#include "portal_image.hpp"
namespace portal::image {
namespace files = ::portal::pal_live::logical;
template <> struct Codec<bool> {
  static optional<bool> from(PyObject* value) noexcept {
    if(!PyBool_Check(value)) return {};
    return value == Py_True;
  }
  static Object to(bool value) noexcept { return Object(PyBool_FromLong(value)); }
};
template <class T> struct Counter {
  static optional<T> from(PyObject* value) noexcept {
    if(!PyLong_CheckExact(value)) return {};
    T n;
    if constexpr(std::is_signed_v<T>) n = PyLong_AsLongLong(value);
    else n = PyLong_AsUnsignedLongLong(value);
    if(PyErr_Occurred()) return {};
    return n;
  }
  static Object to(T n) noexcept {
    if constexpr(std::is_signed_v<T>) return Object(PyLong_FromLongLong(n));
    else return Object(PyLong_FromUnsignedLongLong(n));
  }
};
template <> struct Codec<files::Turn> : Counter<files::Turn> {};
template <> struct Codec<files::Line> : Counter<files::Line> {};

template <class T> struct Codec<std::vector<T>> {
  static optional<std::vector<T>> from(PyObject* row) noexcept {
    if(!PyTuple_CheckExact(row)) return {};
    std::vector<T> values;
    values.reserve(PyTuple_GET_SIZE(row));
    for(Py_ssize_t i = 0; i < PyTuple_GET_SIZE(row); ++i) {
      auto item = Codec<T>::from(PyTuple_GET_ITEM(row, i));
      if(!item) return {};
      values.push_back(std::move(*item));
    }
    return values;
  }
  static Object to(std::vector<T> values) noexcept {
    return sequence(values.size(), [&](std::size_t i) { return Codec<T>::to(std::move(values[i])); });
  }
};
template <class T, class... Fields> struct Record {
  static optional<T> from(PyObject* row) noexcept {
    if(!PyTuple_CheckExact(row)) return {};
    optional<T> result;
    if(!unpack<Fields...>(row, false, [&](Fields... fields) { result = T{std::move(fields)...}; })) return {};
    return result;
  }
};
using L = files::Line;
template <> struct Codec<files::Span> : Record<files::Span, L, L, L, L, L> {};
template <> struct Codec<files::Range> : Record<files::Range, L, L> {
  static Object to(files::Range range) noexcept { return receipt(range.first, range.second); }
};
template <> struct Codec<files::Fragment> {
  static Object to(files::Fragment span) noexcept {
    return std::apply([](auto... fields) { return receipt(fields...); }, span);
  }
};
template <> struct Codec<pal_live::Evidence> {
  static optional<pal_live::Evidence> from(PyObject* row) noexcept {
    if(row == Py_None) return pal_live::Evidence{};
    using S = std::string;
    auto value = Record<files::Delivery, S, S, S, L, std::vector<files::Span>, bool, bool, S, S, files::Ranges, std::vector<S>>::from(row);
    if(!value) return {};
    return pal_live::Evidence{std::move(*value)};
  }
};
template <> struct Codec<pal_live::Visible> {
  static optional<pal_live::Visible> from(PyObject* row) noexcept {
    if(row == Py_None) return pal_live::Visible{};
    auto ids = Codec<std::vector<std::string>>::from(row);
    if(!ids) return {};
    return pal_live::Visible{std::in_place, ids->begin(), ids->end()};
  }
};
template <> struct Codec<files::Context> {
  static Object to(files::Context value) noexcept { return receipt(std::move(value.session), std::move(value.input), value.turn, value.retention); }
};
template <> struct Codec<files::Grant> {
  static Object to(files::Grant value) noexcept {
    return receipt(std::move(value.file_key), std::move(value.digest), value.total_lines, std::move(value.covered), value.empty_file,
                   std::move(value.fragments), std::move(value.result_ids));
  }
};
template <> struct Codec<files::Snapshot> {
  static Object to(files::Snapshot value) noexcept {
    return receipt(std::move(value.file_key), std::move(value.digest), value.total_lines, value.complete, value.created, value.expires,
                   value.source == files::SnapshotSource::mutation);
  }
};
template <class T> struct Codec<std::optional<T>> {
  static Object to(std::optional<T> value) noexcept { return value ? Codec<T>::to(std::move(*value)) : Object(Py_NewRef(Py_None)); }
};
template <class T> struct Codec<files::Receipt<T>> {
  static Object to(files::Receipt<T> result) noexcept {
    if(result.code != files::Code::ok) return receipt(static_cast<unsigned>(result.code), Object(Py_NewRef(Py_None)));
    return receipt(0u, std::move(result.value));
  }
};
}
namespace {
PyModuleDef definition = {PyModuleDef_HEAD_INIT, "_pal_execution_logical", nullptr, 0, nullptr, nullptr, nullptr, nullptr, nullptr};
}
PyMODINIT_FUNC PyInit__pal_execution_logical() {
  return portal::image::create<portal::exports::FileAuthority>(
      &definition, [](PyObject* module) { return PyModule_AddIntConstant(module, "EXECUTION_LOGICAL_VERSION", 1) == 0; });
}
