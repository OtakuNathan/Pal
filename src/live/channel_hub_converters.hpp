#pragma once
namespace portal {
namespace channel_hub_py {
using namespace ::pal::native_v1::channel;
inline optional<HubAction> action(PyObject* value) {
    auto integer = history_py_detail::integer(value);
    if (!integer || *integer > static_cast<unsigned>(HubAction::RemoveComplete))
        return {};
    return static_cast<HubAction>(*integer);
}
inline optional<HubSnapshot> snapshot(PyObject* value) {
    if (!catalog_py_detail::tuple(value, 5))
        return {};
    auto state = history_py_detail::integer(PyTuple_GET_ITEM(value, 0));
    if (!state || *state > static_cast<unsigned>(HubState::Removing))
        return {};
    for (int i = 1; i < 5; ++i)
        if (!PyBool_Check(PyTuple_GET_ITEM(value, i)))
            return {};
    return HubSnapshot{static_cast<HubState>(*state), PyTuple_GET_ITEM(value, 1) == Py_True,
                       PyTuple_GET_ITEM(value, 2) == Py_True, PyTuple_GET_ITEM(value, 3) == Py_True,
                       PyTuple_GET_ITEM(value, 4) == Py_True};
}
}
template <> struct py_backend::converter<::pal::native_v1::channel::HubReduce> {
    using Value = ::pal::native_v1::channel::HubReduce;
    static optional<Value> from(context_t&, PyObject* value) {
        if (!catalog_py_detail::tuple(value, 3))
            return {};
        auto snapshot = channel_hub_py::snapshot(PyTuple_GET_ITEM(value, 0));
        auto action = channel_hub_py::action(PyTuple_GET_ITEM(value, 1));
        if (!snapshot || !action || !PyBool_Check(PyTuple_GET_ITEM(value, 2)))
            return {};
        return Value{*snapshot, *action, PyTuple_GET_ITEM(value, 2) == Py_True};
    }
};
template <> struct py_backend::converter<::pal::native_v1::channel::HubPrepare> {
    using Value = ::pal::native_v1::channel::HubPrepare;
    static optional<Value> from(context_t&, PyObject* value) {
        if (!catalog_py_detail::tuple(value, 2))
            return {};
        auto action = channel_hub_py::action(PyTuple_GET_ITEM(value, 0));
        if (!action || !PyBool_Check(PyTuple_GET_ITEM(value, 1)))
            return {};
        return Value{*action, PyTuple_GET_ITEM(value, 1) == Py_True};
    }
};
template <> struct py_backend::converter<::pal::native_v1::channel::HubSettle> {
    using Value = ::pal::native_v1::channel::HubSettle;
    static optional<Value> from(context_t&, PyObject* value) {
        if (!catalog_py_detail::tuple(value, 2))
            return {};
        auto ticket = history_py_detail::integer(PyTuple_GET_ITEM(value, 0));
        if (!ticket || !*ticket || !PyBool_Check(PyTuple_GET_ITEM(value, 1)))
            return {};
        return Value{*ticket, PyTuple_GET_ITEM(value, 1) == Py_True};
    }
};
template <> struct py_backend::converter<::pal::native_v1::channel::HubReceipt> {
    static PyObject* to(context_t&, ::pal::native_v1::channel::HubReceipt value) {
        auto snapshot = value.value;
        return history_py_detail::checked(Py_BuildValue(
            "(i(iOOOO)K)", static_cast<int>(value.code), static_cast<int>(snapshot.state),
            snapshot.physical ? Py_True : Py_False, snapshot.transport ? Py_True : Py_False,
            snapshot.published ? Py_True : Py_False, snapshot.intent ? Py_True : Py_False,
            static_cast<unsigned long long>(value.ticket)));
    }
};
namespace channel_hub_py {
inline optional<HubPin> pin(py_backend::context_t& ctx, PyObject* value) {
    if (!catalog_py_detail::tuple(value, 2))
        return {};
    auto endpoint = py_backend::converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 0));
    auto mount = history_py_detail::integer(PyTuple_GET_ITEM(value, 1));
    if (!endpoint || !mount || !*mount)
        return {};
    return HubPin{std::move(*endpoint), *mount};
}
inline PyObject* pin_value(py_backend::context_t& ctx, HubPin value) {
    return history_py_detail::checked(Py_BuildValue(
        "(NK)", py_backend::converter<std::string>::to(ctx, std::move(value.endpoint)),
        static_cast<unsigned long long>(value.mount)));
}
inline PyObject* row_value(py_backend::context_t& ctx, HubDirectoryRow row) {
    auto text = [&](std::string value) {
        return py_backend::converter<std::string>::to(ctx, std::move(value));
    };
    auto snapshot = row.lifecycle.value;
    return history_py_detail::checked(Py_BuildValue(
        "(NNNN(iOOOO)KKN)", pin_value(ctx, std::move(row.pin)),
        text(std::move(row.identity.provider)), text(std::move(row.identity.kind)),
        text(std::move(row.identity.binding)), static_cast<int>(snapshot.state),
        snapshot.physical ? Py_True : Py_False, snapshot.transport ? Py_True : Py_False,
        snapshot.published ? Py_True : Py_False, snapshot.intent ? Py_True : Py_False,
        static_cast<unsigned long long>(row.lifecycle.ticket),
        static_cast<unsigned long long>(row.lifecycle.epoch), text(std::move(row.diagnostic))));
}
}
template <> struct py_backend::converter<::pal::native_v1::channel::HubIdentity> {
    using Value = ::pal::native_v1::channel::HubIdentity;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 4))
            return {};
        auto endpoint = converter<std::string>::from(ctx, PyTuple_GET_ITEM(raw, 0));
        auto provider = converter<std::string>::from(ctx, PyTuple_GET_ITEM(raw, 1));
        auto kind = converter<std::string>::from(ctx, PyTuple_GET_ITEM(raw, 2));
        auto binding = converter<std::string>::from(ctx, PyTuple_GET_ITEM(raw, 3));
        if (!endpoint || !provider || !kind || !binding)
            return {};
        return Value{std::move(*endpoint), std::move(*provider), std::move(*kind),
                     std::move(*binding)};
    }
};
template <> struct py_backend::converter<::pal::native_v1::channel::HubPin> {
    using Value = ::pal::native_v1::channel::HubPin;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        return channel_hub_py::pin(ctx, raw);
    }
};
template <> struct py_backend::converter<::pal::native_v1::channel::HubDirectoryPrepare> {
    using Value = ::pal::native_v1::channel::HubDirectoryPrepare;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 2))
            return {};
        auto pin = channel_hub_py::pin(ctx, PyTuple_GET_ITEM(raw, 0));
        auto action =
            converter<::pal::native_v1::channel::HubPrepare>::from(ctx, PyTuple_GET_ITEM(raw, 1));
        if (!pin || !action)
            return {};
        return Value{std::move(*pin), *action};
    }
};
template <> struct py_backend::converter<::pal::native_v1::channel::HubDirectorySettle> {
    using Value = ::pal::native_v1::channel::HubDirectorySettle;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 2))
            return {};
        auto pin = channel_hub_py::pin(ctx, PyTuple_GET_ITEM(raw, 0));
        auto settlement =
            converter<::pal::native_v1::channel::HubSettle>::from(ctx, PyTuple_GET_ITEM(raw, 1));
        if (!pin || !settlement)
            return {};
        return Value{std::move(*pin), *settlement};
    }
};
template <> struct py_backend::converter<::pal::native_v1::channel::HubDirectoryIdentityUpdate> {
    using Value = ::pal::native_v1::channel::HubDirectoryIdentityUpdate;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 4))
            return {};
        auto pin = channel_hub_py::pin(ctx, PyTuple_GET_ITEM(raw, 0));
        auto provider = converter<std::string>::from(ctx, PyTuple_GET_ITEM(raw, 1));
        auto kind = converter<std::string>::from(ctx, PyTuple_GET_ITEM(raw, 2));
        auto binding = converter<std::string>::from(ctx, PyTuple_GET_ITEM(raw, 3));
        if (!pin || !provider || !kind || !binding)
            return {};
        return Value{std::move(*pin), std::move(*provider), std::move(*kind), std::move(*binding)};
    }
};
template <> struct py_backend::converter<::pal::native_v1::channel::HubDiagnostic> {
    using Value = ::pal::native_v1::channel::HubDiagnostic;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 2))
            return {};
        auto pin = channel_hub_py::pin(ctx, PyTuple_GET_ITEM(raw, 0));
        auto text = converter<std::string>::from(ctx, PyTuple_GET_ITEM(raw, 1));
        if (!pin || !text)
            return {};
        return Value{std::move(*pin), std::move(*text)};
    }
};
template <> struct py_backend::converter<::pal::native_v1::channel::HubDirectoryReceipt> {
    using Value = ::pal::native_v1::channel::HubDirectoryReceipt;
    static PyObject* to(context_t& ctx, Value value) {
        auto* row =
            value.row ? channel_hub_py::row_value(ctx, std::move(*value.row)) : Py_NewRef(Py_None);
        if (!row)
            return nullptr;
        return history_py_detail::checked(Py_BuildValue("(iNO)", static_cast<int>(value.code), row,
                                                        value.created ? Py_True : Py_False));
    }
};
template <> struct py_backend::converter<::pal::native_v1::channel::HubDirectoryView> {
    using Value = ::pal::native_v1::channel::HubDirectoryView;
    static PyObject* to(context_t& ctx, Value value) {
        auto* rows = PyList_New(static_cast<Py_ssize_t>(value.rows.size()));
        if (!rows)
            return nullptr;
        for (std::size_t i = 0; i < value.rows.size(); ++i) {
            auto* row = channel_hub_py::row_value(ctx, std::move(value.rows[i]));
            if (!row) {
                Py_DECREF(rows);
                return nullptr;
            }
            PyList_SET_ITEM(rows, static_cast<Py_ssize_t>(i), row);
        }
        auto* recovery = value.recovery ? channel_hub_py::pin_value(ctx, std::move(*value.recovery))
                                        : Py_NewRef(Py_None);
        if (!recovery) {
            Py_DECREF(rows);
            return nullptr;
        }
        return history_py_detail::checked(
            Py_BuildValue("(iNN)", static_cast<int>(value.code), rows, recovery));
    }
};
}
