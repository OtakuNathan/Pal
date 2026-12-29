#pragma once
namespace portal {
namespace review_state_py {
inline optional<::pal::native_v1::memory::review_state::OwnerIdentity>
identity(py_backend::context_t& ctx, PyObject* raw) {
    if (!catalog_py_detail::tuple(raw, 6))
        return {};
    auto* present = PyTuple_GET_ITEM(raw, 0);
    auto endpoint = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 1));
    auto chat = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 2));
    auto thread = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 3));
    auto user = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 4));
    auto* bound = PyTuple_GET_ITEM(raw, 5);
    if (!PyBool_Check(present) || !endpoint || !chat || !thread || !user || !PyBool_Check(bound))
        return {};
    return ::pal::native_v1::memory::review_state::OwnerIdentity{
        present == Py_True, std::move(*endpoint), std::move(*chat),
        std::move(*thread), std::move(*user),     bound == Py_True};
}
}
template <> struct py_backend::converter<::pal::native_v1::memory::review_state::OwnerCheck> {
    using Value = ::pal::native_v1::memory::review_state::OwnerCheck;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 2))
            return {};
        auto saved = review_state_py::identity(ctx, PyTuple_GET_ITEM(raw, 0)),
             incoming = review_state_py::identity(ctx, PyTuple_GET_ITEM(raw, 1));
        if (!saved || !incoming)
            return {};
        return Value{std::move(*saved), std::move(*incoming)};
    }
};
template <> struct py_backend::converter<::pal::native_v1::memory::review_state::PendingQuery> {
    using Value = ::pal::native_v1::memory::review_state::PendingQuery;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 2))
            return {};
        auto incoming = review_state_py::identity(ctx, PyTuple_GET_ITEM(raw, 0));
        auto* rows = PyTuple_GET_ITEM(raw, 1);
        if (!incoming || !PyTuple_Check(rows))
            return {};
        Value value{std::move(*incoming), {}};
        auto count = PyTuple_GET_SIZE(rows);
        value.candidates.reserve(static_cast<std::size_t>(count));
        for (Py_ssize_t i = 0; i < count; ++i) {
            auto* row = PyTuple_GET_ITEM(rows, i);
            if (!catalog_py_detail::tuple(row, 2))
                return {};
            auto* completed = PyTuple_GET_ITEM(row, 0);
            auto owner = review_state_py::identity(ctx, PyTuple_GET_ITEM(row, 1));
            if (!PyBool_Check(completed) || !owner)
                return {};
            value.candidates.push_back({completed == Py_True, std::move(*owner)});
        }
        return value;
    }
};
template <> struct py_backend::converter<::pal::native_v1::memory::review_state::Action> {
    using Value = ::pal::native_v1::memory::review_state::Action;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 5))
            return {};
        auto revision = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 0)),
             operation = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 1)),
             candidate = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 2)),
             field = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 3));
        auto* value = PyTuple_GET_ITEM(raw, 4);
        if (!revision || !operation || !candidate || !field)
            return {};
        std::optional<std::string> text;
        if (value != Py_None) {
            auto converted = catalog_py_detail::text(ctx, value);
            if (!converted)
                return {};
            text = std::move(*converted);
        }
        return Value{std::move(*revision), std::move(*operation), std::move(*candidate),
                     std::move(*field), std::move(text)};
    }
};
template <> struct py_backend::converter<::pal::native_v1::memory::review_state::PanelFacts> {
    using Value = ::pal::native_v1::memory::review_state::PanelFacts;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 8))
            return {};
        std::array<std::string, 6> fields;
        for (std::size_t i = 0; i < fields.size(); ++i) {
            auto value =
                catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, static_cast<Py_ssize_t>(i)));
            if (!value)
                return {};
            fields[i] = std::move(*value);
        }
        auto* notice = PyTuple_GET_ITEM(raw, 6);
        auto* opening = PyTuple_GET_ITEM(raw, 7);
        if (!PyBool_Check(notice) || !PyBool_Check(opening))
            return {};
        return Value{std::move(fields[0]), std::move(fields[1]), std::move(fields[2]),
                     std::move(fields[3]), std::move(fields[4]), std::move(fields[5]),
                     notice == Py_True,    opening == Py_True};
    }
};
template <> struct py_backend::converter<::pal::native_v1::memory::review_state::Reply> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::memory::review_state::Reply value) {
        return history_py_detail::checked(
            Py_BuildValue("(iNNO)", static_cast<int>(value.code),
                          converter<std::string>::to(ctx, std::move(value.diagnostic)),
                          converter<std::string>::to(ctx, std::move(value.state)),
                          value.submit ? Py_True : Py_False));
    }
};
template <> struct py_backend::converter<::pal::native_v1::memory::review_state::BatchReply> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::memory::review_state::BatchReply value) {
        return history_py_detail::checked(
            Py_BuildValue("(iNNNON)", static_cast<int>(value.code),
                          converter<std::string>::to(ctx, std::move(value.diagnostic)),
                          converter<std::string>::to(ctx, std::move(value.requests)),
                          converter<std::string>::to(ctx, std::move(value.digest)),
                          value.requires_source_validation ? Py_True : Py_False,
                          catalog_py_detail::strings_to(ctx, value.source_refs)));
    }
};
}
