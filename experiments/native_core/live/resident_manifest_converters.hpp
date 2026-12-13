#pragma once
namespace portal {
template <> struct py_backend::converter<::pal::native_v1::persistence::manifest::HeaderQuery> {
    using Value = ::pal::native_v1::persistence::manifest::HeaderQuery;
    static optional<Value> from(context_t&, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 2))
            return {};
        auto* snapshot = PyTuple_GET_ITEM(raw, 0);
        auto* expected = PyTuple_GET_ITEM(raw, 1);
        if (!PyBytes_CheckExact(snapshot) || !PyBytes_CheckExact(expected))
            return {};
        if (static_cast<std::uint64_t>(PyBytes_GET_SIZE(snapshot)) >
                ::pal::native_v1::persistence::max_record ||
            static_cast<std::uint64_t>(PyBytes_GET_SIZE(expected)) >
                ::pal::native_v1::persistence::max_record)
            return {};
        auto* first = reinterpret_cast<unsigned char const*>(PyBytes_AS_STRING(snapshot));
        auto* second = reinterpret_cast<unsigned char const*>(PyBytes_AS_STRING(expected));
        return Value{{first, first + PyBytes_GET_SIZE(snapshot)},
                     {second, second + PyBytes_GET_SIZE(expected)}};
    }
};
template <> struct py_backend::converter<::pal::native_v1::persistence::manifest::HeaderCode> {
    static PyObject* to(context_t&, ::pal::native_v1::persistence::manifest::HeaderCode value) {
        return PyLong_FromLong(static_cast<long>(value));
    }
};
template <> struct py_backend::converter<::pal::native_v1::persistence::manifest::Query> {
    using Value = ::pal::native_v1::persistence::manifest::Query;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        using namespace ::pal::native_v1::persistence::manifest;
        using catalog_py_detail::text;
        using catalog_py_detail::tuple;
        if (!tuple(raw, 5))
            return {};
        auto host = text(ctx, PyTuple_GET_ITEM(raw, 0));
        auto* current = PyTuple_GET_ITEM(raw, 1);
        auto mode = history_py_detail::integer(PyTuple_GET_ITEM(raw, 2));
        auto digest = text(ctx, PyTuple_GET_ITEM(raw, 3));
        auto* stored = PyTuple_GET_ITEM(raw, 4);
        if (!host || !mode || *mode > 2 || !digest || !PyTuple_CheckExact(current) ||
            !PyTuple_CheckExact(stored))
            return {};
        Value out{std::move(*host), {}, static_cast<Mode>(*mode), std::move(*digest), {}};
        out.current.reserve(PyTuple_GET_SIZE(current));
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(current); ++i) {
            auto* row = PyTuple_GET_ITEM(current, i);
            if (!tuple(row, 4))
                return {};
            auto id = text(ctx, PyTuple_GET_ITEM(row, 0));
            auto schema = text(ctx, PyTuple_GET_ITEM(row, 1));
            auto readable = catalog_py_detail::strings(ctx, PyTuple_GET_ITEM(row, 2));
            auto* order = PyTuple_GET_ITEM(row, 3);
            if (!id || !schema || !readable || !PyLong_CheckExact(order))
                return {};
            auto rank = PyLong_AsLongLong(order);
            if (PyErr_Occurred()) {
                PyErr_Clear();
                return {};
            }
            out.current.push_back({std::move(*id), std::move(*schema), std::move(*readable),
                                   static_cast<std::int64_t>(rank)});
        }
        out.stored.reserve(PyTuple_GET_SIZE(stored));
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(stored); ++i) {
            auto* row = PyTuple_GET_ITEM(stored, i);
            if (!tuple(row, 4))
                return {};
            auto id = text(ctx, PyTuple_GET_ITEM(row, 0));
            auto schema = text(ctx, PyTuple_GET_ITEM(row, 1));
            auto* record = PyTuple_GET_ITEM(row, 2);
            auto* payload = PyTuple_GET_ITEM(row, 3);
            if (!id || !schema || !PyBool_Check(record) || !PyBool_Check(payload))
                return {};
            out.stored.push_back(
                {std::move(*id), std::move(*schema), record == Py_True, payload == Py_True});
        }
        return out;
    }
};
template <> struct py_backend::converter<::pal::native_v1::persistence::manifest::Receipt> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::persistence::manifest::Receipt value) {
        using catalog_py_detail::strings_to;
        return history_py_detail::checked(
            Py_BuildValue("(iNNONNNNN)", static_cast<int>(value.code),
                          converter<std::string>::to(ctx, std::move(value.digest)),
                          converter<std::string>::to(ctx, std::move(value.legacy_digest)),
                          value.add_checklist ? Py_True : Py_False, strings_to(ctx, value.order),
                          converter<std::string>::to(ctx, std::move(value.module)),
                          strings_to(ctx, value.missing), strings_to(ctx, value.extra),
                          strings_to(ctx, value.duplicates)));
    }
};

template <> struct py_backend::converter<::pal::native_v1::persistence::manifest::RecoveryQuery> {
    using Value = ::pal::native_v1::persistence::manifest::RecoveryQuery;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        using namespace ::pal::native_v1::persistence::manifest;
        if (!catalog_py_detail::tuple(raw, 5) || !PyBool_Check(PyTuple_GET_ITEM(raw, 4)))
            return {};
        auto descriptors = converter<Query>::from(ctx, PyTuple_GET_ITEM(raw, 0));
        auto sequence = history_py_detail::integer(PyTuple_GET_ITEM(raw, 1));
        auto digest = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 2));
        auto* snapshot = PyTuple_GET_ITEM(raw, 3);
        if (!descriptors || !sequence || !digest || !PyBytes_CheckExact(snapshot) ||
            static_cast<std::uint64_t>(PyBytes_GET_SIZE(snapshot)) >
                ::pal::native_v1::persistence::max_record)
            return {};
        auto* first = reinterpret_cast<unsigned char const*>(PyBytes_AS_STRING(snapshot));
        return Value{std::move(*descriptors),
                     *sequence,
                     std::move(*digest),
                     {first, first + PyBytes_GET_SIZE(snapshot)},
                     PyTuple_GET_ITEM(raw, 4) == Py_True};
    }
};
template <> struct py_backend::converter<::pal::native_v1::persistence::manifest::RecoveryReceipt> {
    using Value = ::pal::native_v1::persistence::manifest::RecoveryReceipt;
    static PyObject* to(context_t& ctx, Value value) {
        using namespace ::pal::native_v1::persistence::manifest;
        return history_py_detail::checked(Py_BuildValue(
            "(iNNNNKNN)", static_cast<int>(value.code),
            converter<Receipt>::to(ctx, std::move(value.manifest)), PyBool_FromLong(value.upgraded),
            PyBytes_FromStringAndSize(reinterpret_cast<char const*>(value.snapshot.data()),
                                      value.snapshot.size()),
            PyBytes_FromStringAndSize(reinterpret_cast<char const*>(value.history.data()),
                                      value.history.size()),
            static_cast<unsigned long long>(value.history_count),
            PyBytes_FromStringAndSize(reinterpret_cast<char const*>(value.memory_metadata.data()),
                                      value.memory_metadata.size()),
            PyBytes_FromStringAndSize(reinterpret_cast<char const*>(value.history_root.data()),
                                      value.history_root.size())));
    }
};

template <>
struct py_backend::converter<::pal::native_v1::persistence::snapshot_transaction::Query> {
    using Value = ::pal::native_v1::persistence::snapshot_transaction::Query;
    static optional<Value> from(context_t& ctx, PyObject* value) {
        using namespace ::pal::native_v1::persistence::snapshot_transaction;
        if (!catalog_py_detail::tuple(value, 2))
            return {};
        auto mode = history_py_detail::integer(PyTuple_GET_ITEM(value, 0));
        auto modules = catalog_py_detail::strings(ctx, PyTuple_GET_ITEM(value, 1));
        if (!mode || *mode > 2 || !modules)
            return {};
        return Value{static_cast<Mode>(*mode), std::move(*modules)};
    }
};
template <>
struct py_backend::converter<::pal::native_v1::persistence::snapshot_transaction::Step> {
    using Value = ::pal::native_v1::persistence::snapshot_transaction::Step;
    static PyObject* to(context_t& ctx, Value value) {
        return history_py_detail::checked(
            Py_BuildValue("(iiKKNN)", static_cast<int>(value.code), static_cast<int>(value.action),
                          static_cast<unsigned long long>(value.ticket),
                          static_cast<unsigned long long>(value.index),
                          converter<std::string>::to(ctx, std::move(value.module)),
                          catalog_py_detail::strings_to(ctx, value.failures)));
    }
};
template <>
struct py_backend::converter<::pal::native_v1::persistence::snapshot_transaction::Receipt> {
    using Value = ::pal::native_v1::persistence::snapshot_transaction::Receipt;
    static optional<Value> from(context_t& ctx, PyObject* value) {
        using namespace ::pal::native_v1::persistence::snapshot_transaction;
        if (!catalog_py_detail::tuple(value, 6))
            return {};
        auto action = history_py_detail::integer(PyTuple_GET_ITEM(value, 0));
        auto ticket = history_py_detail::integer(PyTuple_GET_ITEM(value, 1));
        auto index = history_py_detail::integer(PyTuple_GET_ITEM(value, 2));
        auto module = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(value, 3));
        auto result = history_py_detail::integer(PyTuple_GET_ITEM(value, 4));
        auto diagnostic = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(value, 5));
        if (!action || *action < 1 || *action > 5 || !ticket || !index ||
            *index > std::numeric_limits<std::size_t>::max() || !module || !result || *result > 2 ||
            !diagnostic)
            return {};
        return Value{static_cast<Action>(*action),     *ticket,
                     static_cast<std::size_t>(*index), std::move(*module),
                     static_cast<Result>(*result),     std::move(*diagnostic)};
    }
};
template <> struct py_backend::converter<::pal::native_v1::persistence::snapshot_transaction::Ack> {
    static PyObject* to(context_t&,
                        ::pal::native_v1::persistence::snapshot_transaction::Ack value) {
        return history_py_detail::checked(
            Py_BuildValue("(iO)", static_cast<int>(value.code),
                          value.continue_after_failure ? Py_True : Py_False));
    }
};
}
