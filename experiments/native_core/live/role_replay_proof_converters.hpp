#pragma once
#include <algorithm>
#include <cmath>
#include <vector>

namespace portal {
namespace role_replay_proof_py {
namespace proof = ::pal::native_v1::model::role_replay_proof;
inline std::optional<std::string_view> utf8(PyObject* value) noexcept {
  Py_ssize_t size{};
  auto* bytes = PyUnicode_AsUTF8AndSize(value, &size);
  if(!bytes) return {};
  return std::string_view(bytes, static_cast<std::size_t>(size));
}
inline bool append_json(proof::Writer& writer, PyObject* value, unsigned depth, std::size_t& nodes, bool allow_nonfinite = false) {
  // The existing native JSON domain is bounded; no arbitrary language
  // object methods, cycles, or dynamic attribute access are admitted here.
  if(depth > 128 || ++nodes > 2'000'000) return false;
  if(value == Py_None) return writer.append("null");
  if(value == Py_True) return writer.append("true");
  if(value == Py_False) return writer.append("false");
  if(PyUnicode_CheckExact(value)) {
    auto bytes = utf8(value);
    return bytes && writer.string(*bytes);
  }
  if(PyLong_CheckExact(value) || PyFloat_CheckExact(value)) {
    if(PyFloat_CheckExact(value) && !std::isfinite(PyFloat_AS_DOUBLE(value))) {
      if(!allow_nonfinite) return false;
      const auto number = PyFloat_AS_DOUBLE(value);
      return writer.append(std::isnan(number) ? "NaN" : number < 0 ? "-Infinity" : "Infinity");
    }
    py_backend::object_ref text(PyLong_CheckExact(value) ? PyObject_Str(value) : PyObject_Repr(value), py_backend::ref_policy::owned);
    if(!text.get()) return false;
    auto bytes = utf8(text.get());
    return bytes && writer.append(*bytes);
  }
  if(PyList_CheckExact(value) || PyTuple_CheckExact(value)) {
    if(!writer.append("[")) return false;
    const bool list = PyList_CheckExact(value);
    const auto count = list ? PyList_GET_SIZE(value) : PyTuple_GET_SIZE(value);
    for(Py_ssize_t i = 0; i < count; ++i) {
      if(i && !writer.append(",")) return false;
      if(!append_json(writer, list ? PyList_GET_ITEM(value, i) : PyTuple_GET_ITEM(value, i), depth + 1, nodes, allow_nonfinite)) return false;
    }
    return writer.append("]");
  }
  if(PyDict_CheckExact(value)) {
    // These references are local to the synchronous converter. The exact
    // dict is retained by the caller, and no Python callback can escape.
    struct Member {
      std::string key;
      PyObject* value;
    };
    std::vector<Member> members;
    members.reserve(static_cast<std::size_t>(PyDict_Size(value)));
    PyObject* key = nullptr;
    PyObject* item = nullptr;
    Py_ssize_t position = 0;
    while(PyDict_Next(value, &position, &key, &item)) {
      if(!PyUnicode_CheckExact(key)) return false;
      auto bytes = utf8(key);
      if(!bytes) return false;
      members.push_back({std::string(*bytes), item});
    }
    // Valid UTF-8 byte ordering is the same as Unicode scalar ordering.
    std::ranges::sort(members, {}, &Member::key);
    if(!writer.append("{")) return false;
    for(std::size_t i = 0; i < members.size(); ++i) {
      if(i && !writer.append(",")) return false;
      if(!writer.string(members[i].key) || !writer.append(":") || !append_json(writer, members[i].value, depth + 1, nodes, allow_nonfinite)) return false;
    }
    return writer.append("}");
  }
  return false;
}
inline bool shape(PyObject* payload, bool compact) noexcept {
  if(!PyDict_CheckExact(payload) || PyDict_Size(payload) != 5) return false;
  auto text = [&](char const* name) {
    auto* value = PyDict_GetItemString(payload, name);
    return value && PyUnicode_CheckExact(value);
  };
  if(compact) {
    auto* data = PyDict_GetItemString(payload, "payload");
    auto* source = PyDict_GetItemString(payload, "source_payload");
    return text("wire_shape") && text("endpoint_id") && text("model_id") && data && PyDict_CheckExact(data) && source &&
           (source == Py_None || PyDict_CheckExact(source));
  }
  auto* parts = PyDict_GetItemString(payload, "parts");
  auto* replay = PyDict_GetItemString(payload, "replay");
  return text("message_id") && text("role") && text("state") && parts && PyList_CheckExact(parts) && replay && PyDict_CheckExact(replay);
}
}
template <> struct py_backend::converter<::pal::native_v1::model::role_replay_proof::Input> {
  using Input = ::pal::native_v1::model::role_replay_proof::Input;
  static optional<Input> from(context_t&, PyObject* raw) {
    using namespace role_replay_proof_py;
    if(!PyTuple_CheckExact(raw) || PyTuple_GET_SIZE(raw) != 2 || !PyBool_Check(PyTuple_GET_ITEM(raw, 0))) return Input{};
    bool compact = PyTuple_GET_ITEM(raw, 0) == Py_True;
    auto* payload = PyTuple_GET_ITEM(raw, 1);
    if(!shape(payload, compact)) return Input{};
    proof::Writer writer;
    std::size_t nodes = 0;
    if(!append_json(writer, payload, 0, nodes)) {
      if(PyErr_Occurred()) {
        PyErr_Clear();
        return Input{proof::Code::conversion};
      }
      return Input{writer.valid() ? proof::Code::invalid : proof::Code::crypto};
    }
    return proof::input(writer.finish(), compact);
  }
};
template <> struct py_backend::converter<::pal::native_v1::model::role_replay_proof::Receipt> {
  using Receipt = ::pal::native_v1::model::role_replay_proof::Receipt;
  static PyObject* to(context_t& ctx, Receipt value) {
    return history_py_detail::checked(Py_BuildValue("(iN)", static_cast<int>(value.code), converter<std::string>::to(ctx, std::move(value.digest))));
  }
};
}
