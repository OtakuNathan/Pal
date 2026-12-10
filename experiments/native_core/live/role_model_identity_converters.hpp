#pragma once
namespace portal {
namespace role_identity_py {
namespace identity = ::pal::native_v1::model::role_model_identity;
inline bool endpoint_shape(PyObject* value) noexcept {
  constexpr const char* keys[] = {"endpoint_id",
                                  "provider",
                                  "model_id",
                                  "display_name",
                                  "wire_shape",
                                  "transport",
                                  "base_url",
                                  "auth_kind",
                                  "credential_ref",
                                  "context_window",
                                  "max_output_tokens",
                                  "thinking_levels_blob",
                                  "default_thinking_level",
                                  "supports_tools",
                                  "supports_streaming",
                                  "supports_vision",
                                  "input_modalities_blob",
                                  "output_modalities_blob",
                                  "priority",
                                  "enabled",
                                  "capabilities_blob",
                                  "notes"};
  if(!PyDict_CheckExact(value) || PyDict_Size(value) != std::size(keys)) return false;
  for(auto key : keys)
    if(!PyDict_GetItemString(value, key)) return false;
  return true;
}
inline std::u32string unicode_points(PyObject* value) {
  // Own the code units immediately; no Python reference survives conversion.
  std::u32string result;
  auto size = PyUnicode_GET_LENGTH(value);
  result.reserve(static_cast<std::size_t>(size));
  const int kind = PyUnicode_KIND(value);
  const void* data = PyUnicode_DATA(value);
  for(Py_ssize_t i = 0; i < size; ++i) result.push_back(static_cast<char32_t>(PyUnicode_READ(kind, data, i)));
  return result;
}
}
template <> struct py_backend::converter<role_identity_py::identity::FingerprintInput> {
  using Input = role_identity_py::identity::FingerprintInput;
  static optional<Input> from(context_t&, PyObject* raw) {
    namespace identity = role_identity_py::identity;
    if(!role_identity_py::endpoint_shape(raw)) return Input{};
    identity::Writer writer;
    std::size_t nodes = 0;
    if(!role_replay_proof_py::append_json(writer, raw, 0, nodes, true)) {
      if(PyErr_Occurred()) {
        PyErr_Clear();
        return Input{{identity::Code::conversion}};
      }
      return Input{{writer.valid() ? identity::Code::invalid : identity::Code::crypto}};
    }
    return Input{writer.finish()};
  }
};
template <> struct py_backend::converter<role_identity_py::identity::ScopeInput> {
  using Input = role_identity_py::identity::ScopeInput;
  static optional<Input> from(context_t&, PyObject* raw) {
    if(!PyTuple_CheckExact(raw) || PyTuple_GET_SIZE(raw) != 2 || !PyUnicode_CheckExact(PyTuple_GET_ITEM(raw, 0)) ||
       !PyUnicode_CheckExact(PyTuple_GET_ITEM(raw, 1)))
      return Input{false};
    return Input{true, role_identity_py::unicode_points(PyTuple_GET_ITEM(raw, 0)), role_identity_py::unicode_points(PyTuple_GET_ITEM(raw, 1))};
  }
};
}
