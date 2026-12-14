#pragma once
namespace portal {
namespace identity_py_detail {
namespace identity = ::pal::native_v1::identity;
using catalog_py_detail::text;
using catalog_py_detail::tuple;
inline bool optional_text(py_backend::context_t& ctx, PyObject* value,
                          std::optional<std::string>& out) {
    if (value == Py_None)
        return true;
    auto parsed = text(ctx, value);
    if (!parsed)
        return false;
    out.emplace(std::move(*parsed));
    return true;
}
inline PyObject* string_to(py_backend::context_t& ctx, std::string value) {
    return history_py_detail::checked(
        py_backend::converter<std::string>::to(ctx, std::move(value)));
}
inline PyObject* optional_to(py_backend::context_t& ctx, std::optional<std::string> value) {
    return value ? string_to(ctx, std::move(*value)) : Py_NewRef(Py_None);
}
inline optional<identity::Persona> persona_from(py_backend::context_t& ctx, PyObject* value) {
    if (!tuple(value, 6))
        return {};
    auto id = text(ctx, PyTuple_GET_ITEM(value, 0));
    auto name = text(ctx, PyTuple_GET_ITEM(value, 1));
    auto language = text(ctx, PyTuple_GET_ITEM(value, 2));
    auto policies = catalog_py_detail::strings(ctx, PyTuple_GET_ITEM(value, 5));
    std::optional<std::string> vibe, tone;
    if (!id || !name || !language || !policies ||
        !optional_text(ctx, PyTuple_GET_ITEM(value, 3), vibe) ||
        !optional_text(ctx, PyTuple_GET_ITEM(value, 4), tone))
        return {};
    return identity::Persona{std::move(*id),  std::move(*name), std::move(*language),
                             std::move(vibe), std::move(tone),  std::move(*policies)};
}
inline optional<identity::Preferences> preferences_from(py_backend::context_t& ctx,
                                                        PyObject* value) {
    if (!tuple(value, 4))
        return {};
    auto id = text(ctx, PyTuple_GET_ITEM(value, 0));
    std::optional<std::string> style, timezone;
    auto* raw = PyTuple_GET_ITEM(value, 3);
    if (!id || !optional_text(ctx, PyTuple_GET_ITEM(value, 1), style) ||
        !optional_text(ctx, PyTuple_GET_ITEM(value, 2), timezone) || !PyTuple_CheckExact(raw))
        return {};
    std::vector<identity::PreferenceEntry> entries;
    entries.reserve(PyTuple_GET_SIZE(raw));
    for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(raw); ++i) {
        auto* row = PyTuple_GET_ITEM(raw, i);
        if (!tuple(row, 3))
            return {};
        auto key = text(ctx, PyTuple_GET_ITEM(row, 0));
        auto encoded = text(ctx, PyTuple_GET_ITEM(row, 1));
        auto display = text(ctx, PyTuple_GET_ITEM(row, 2));
        if (!key || !encoded || !display)
            return {};
        entries.push_back({std::move(*key), std::move(*encoded), std::move(*display)});
    }
    return identity::Preferences{std::move(*id), std::move(style), std::move(timezone),
                                 std::move(entries)};
}
inline PyObject* persona_to(py_backend::context_t& ctx, std::optional<identity::Persona> value) {
    if (!value)
        return Py_NewRef(Py_None);
    auto policies = catalog_py_detail::strings_to(ctx, value->policies);
    return history_py_detail::checked(Py_BuildValue(
        "(NNNNNN)", string_to(ctx, std::move(value->id)), string_to(ctx, std::move(value->name)),
        string_to(ctx, std::move(value->language)), optional_to(ctx, std::move(value->vibe)),
        optional_to(ctx, std::move(value->tone)), policies));
}
inline PyObject* preferences_to(py_backend::context_t& ctx,
                                std::optional<identity::Preferences> value) {
    if (!value)
        return Py_NewRef(Py_None);
    py_backend::object_ref entries(history_py_detail::checked(PyTuple_New(value->entries.size())),
                                   py_backend::ref_policy::owned);
    for (std::size_t i = 0; i < value->entries.size(); ++i) {
        auto& entry = value->entries[i];
        PyTuple_SET_ITEM(
            entries.get(), i,
            history_py_detail::checked(Py_BuildValue("(NNN)", string_to(ctx, std::move(entry.key)),
                                                     string_to(ctx, std::move(entry.encoded_value)),
                                                     string_to(ctx, std::move(entry.display)))));
    }
    return history_py_detail::checked(Py_BuildValue(
        "(NNNN)", string_to(ctx, std::move(value->id)), optional_to(ctx, std::move(value->style)),
        optional_to(ctx, std::move(value->timezone)), entries.release()));
}
}
template <> struct py_backend::converter<::pal::native_v1::identity::Snapshot> {
    using Value = ::pal::native_v1::identity::Snapshot;
    static optional<Value> from(context_t& ctx, PyObject* value) {
        using namespace identity_py_detail;
        if (!tuple(value, 2))
            return {};
        Value out;
        if (auto* item = PyTuple_GET_ITEM(value, 0); item != Py_None) {
            auto persona = persona_from(ctx, item);
            if (!persona)
                return {};
            out.persona.emplace(std::move(*persona));
        }
        if (auto* item = PyTuple_GET_ITEM(value, 1); item != Py_None) {
            auto preferences = preferences_from(ctx, item);
            if (!preferences)
                return {};
            out.preferences.emplace(std::move(*preferences));
        }
        return out;
    }
    static PyObject* to(context_t& ctx, Value value) {
        using namespace identity_py_detail;
        return history_py_detail::checked(
            Py_BuildValue("(NN)", persona_to(ctx, std::move(value.persona)),
                          preferences_to(ctx, std::move(value.preferences))));
    }
};
template <> struct py_backend::converter<::pal::native_v1::identity::PublishCode> {
    static PyObject* to(context_t&, ::pal::native_v1::identity::PublishCode value) {
        return PyLong_FromLong(static_cast<long>(value));
    }
};
template <> struct py_backend::converter<::pal::native_v1::identity::PromptSelection> {
    using Value = ::pal::native_v1::identity::PromptSelection;
    static optional<Value> from(context_t& ctx, PyObject* value) {
        using namespace identity_py_detail;
        if (!tuple(value, 2) || !PyBool_Check(PyTuple_GET_ITEM(value, 1)))
            return {};
        auto pinned = text(ctx, PyTuple_GET_ITEM(value, 0));
        if (!pinned)
            return {};
        return Value{std::move(*pinned), PyTuple_GET_ITEM(value, 1) == Py_True};
    }
};
template <> struct py_backend::converter<::pal::native_v1::identity::PromptText> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::identity::PromptText value) {
        using namespace identity_py_detail;
        return history_py_detail::checked(
            Py_BuildValue("(NN)", string_to(ctx, std::move(value.system)),
                          string_to(ctx, std::move(value.developer))));
    }
};
}
