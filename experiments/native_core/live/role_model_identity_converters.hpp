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
    if (!PyDict_CheckExact(value) || PyDict_Size(value) != std::size(keys))
        return false;
    for (auto key : keys)
        if (!PyDict_GetItemString(value, key))
            return false;
    return true;
}
inline std::u32string unicode_points(PyObject* value) {
    // Own the code units immediately; no Python reference survives conversion.
    std::u32string result;
    auto size = PyUnicode_GET_LENGTH(value);
    result.reserve(static_cast<std::size_t>(size));
    const int kind = PyUnicode_KIND(value);
    const void* data = PyUnicode_DATA(value);
    for (Py_ssize_t i = 0; i < size; ++i)
        result.push_back(static_cast<char32_t>(PyUnicode_READ(kind, data, i)));
    return result;
}
}
template <> struct py_backend::converter<role_identity_py::identity::FingerprintInput> {
    using Input = role_identity_py::identity::FingerprintInput;
    static optional<Input> from(context_t&, PyObject* raw) {
        namespace identity = role_identity_py::identity;
        if (!role_identity_py::endpoint_shape(raw))
            return Input{};
        identity::Writer writer;
        std::size_t nodes = 0;
        if (!role_replay_proof_py::append_json(writer, raw, 0, nodes, true)) {
            if (PyErr_Occurred()) {
                PyErr_Clear();
                return Input{{identity::Code::conversion}};
            }
            return Input{{writer.valid() ? identity::Code::invalid : identity::Code::crypto}};
        }
        return Input{writer.finish()};
    }
};
// The committed configuration fingerprint has a fixed field projection.
template <> struct py_backend::converter<role_identity_py::identity::ConfigurationInput> {
    using Input = role_identity_py::identity::ConfigurationInput;
    static optional<Input> from(context_t&, PyObject* raw) {
        namespace identity = role_identity_py::identity;
        if (!PyTuple_CheckExact(raw) || PyTuple_GET_SIZE(raw) != 3)
            return Input{};
        auto* spec = PyTuple_GET_ITEM(raw, 0);
        auto* adapter = PyTuple_GET_ITEM(raw, 1);
        auto* bindings = PyTuple_GET_ITEM(raw, 2);
        if (!role_identity_py::endpoint_shape(spec) || !PyUnicode_CheckExact(adapter) ||
            !PyTuple_CheckExact(bindings))
            return Input{};
        for (auto key : {"auth_kind", "base_url", "credential_ref", "default_thinking_level",
                         "endpoint_id", "model_id", "provider", "wire_shape"})
            if (!PyUnicode_CheckExact(PyDict_GetItemString(spec, key)))
                return Input{};
        for (auto key : {"supports_streaming", "supports_tools", "supports_vision"})
            if (!PyBool_Check(PyDict_GetItemString(spec, key)))
                return Input{};
        for (auto key : {"context_window", "max_output_tokens"}) {
            auto* value = PyDict_GetItemString(spec, key);
            if (value != Py_None && !PyLong_CheckExact(value))
                return Input{};
        }
        if (!PyDict_CheckExact(PyDict_GetItemString(spec, "capabilities_blob")))
            return Input{};
        auto* levels = PyDict_GetItemString(spec, "thinking_levels_blob");
        if (!PyList_CheckExact(levels))
            return Input{};
        for (Py_ssize_t i = 0; i < PyList_GET_SIZE(levels); ++i)
            if (!PyUnicode_CheckExact(PyList_GET_ITEM(levels, i)))
                return Input{};
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(bindings); ++i) {
            auto* binding = PyTuple_GET_ITEM(bindings, i);
            if (!PyTuple_CheckExact(binding) || PyTuple_GET_SIZE(binding) != 3)
                return Input{};
            for (Py_ssize_t j = 0; j < 3; ++j)
                if (!PyUnicode_CheckExact(PyTuple_GET_ITEM(binding, j)))
                    return Input{};
        }
        struct Field {
            const char* output;
            const char* source;
        };
        static constexpr Field fields[] = {{"adapter", nullptr},
                                           {"auth_kind", "auth_kind"},
                                           {"base_url", "base_url"},
                                           {"capabilities_blob", "capabilities_blob"},
                                           {"context_window", "context_window"},
                                           {"credential_ref", "credential_ref"},
                                           {"declared_spec_revision", nullptr},
                                           {"default_thinking_level", "default_thinking_level"},
                                           {"endpoint_id", "endpoint_id"},
                                           {"max_output_tokens", "max_output_tokens"},
                                           {"model_id", "model_id"},
                                           {"provider", "provider"},
                                           {"replay_compatible_bindings", nullptr},
                                           {"supports_streaming", "supports_streaming"},
                                           {"supports_tools", "supports_tools"},
                                           {"supports_vision", "supports_vision"},
                                           {"thinking_levels", "thinking_levels_blob"},
                                           {"wire_shape", "wire_shape"}};
        identity::Writer writer;
        std::size_t nodes = 0;
        auto failure = [&]() -> Input {
            if (PyErr_Occurred()) {
                PyErr_Clear();
                return {{identity::Code::conversion}};
            }
            return {{writer.valid() ? identity::Code::invalid : identity::Code::crypto}};
        };
        if (!writer.append("{"))
            return failure();
        for (std::size_t i = 0; i < std::size(fields); ++i) {
            const auto field = fields[i];
            if ((i && !writer.append(", ")) || !writer.string(field.output) || !writer.append(": "))
                return failure();
            if (i == 6) {
                if (!writer.append("\"\""))
                    return failure();
                continue;
            }
            auto* value = field.source ? PyDict_GetItemString(spec, field.source)
                          : i == 0     ? adapter
                                       : bindings;
            if (!value)
                return failure();
            if ((i == 4 || i == 9) && value == Py_None) {
                if (!writer.append("0"))
                    return failure();
                continue;
            }
            if (!role_replay_proof_py::append_json<true>(writer, value, 0, nodes, true))
                return failure();
        }
        if (!writer.append("}"))
            return failure();
        return Input{writer.finish()};
    }
};
template <> struct py_backend::converter<role_identity_py::identity::ScopeInput> {
    using Input = role_identity_py::identity::ScopeInput;
    static optional<Input> from(context_t&, PyObject* raw) {
        if (!PyTuple_CheckExact(raw) || PyTuple_GET_SIZE(raw) != 2 ||
            !PyUnicode_CheckExact(PyTuple_GET_ITEM(raw, 0)) ||
            !PyUnicode_CheckExact(PyTuple_GET_ITEM(raw, 1)))
            return Input{false};
        return Input{true, role_identity_py::unicode_points(PyTuple_GET_ITEM(raw, 0)),
                     role_identity_py::unicode_points(PyTuple_GET_ITEM(raw, 1))};
    }
};
}
