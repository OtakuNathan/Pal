#pragma once
namespace portal {
namespace channel_buffer_py {
using namespace ::pal::native_v1::channel;
inline auto integer(PyObject* value) {
    return history_py_detail::integer(value);
}
inline optional<DeliverySlot> slot(py_backend::context_t& ctx, PyObject* value) {
    if (!catalog_py_detail::tuple(value, 11))
        return {};
    auto at = [value](int i) { return PyTuple_GET_ITEM(value, i); };
    auto payload = integer(at(0)), kind = integer(at(1)), opaque = integer(at(8)),
         attempts = integer(at(9));
    auto id = py_backend::converter<std::string>::from(ctx, at(2)),
         item_id = py_backend::converter<std::string>::from(ctx, at(3)),
         subtype = py_backend::converter<std::string>::from(ctx, at(4));
    auto text = py_backend::converter<std::string>::from(ctx, at(6)),
         reasoning = py_backend::converter<std::string>::from(ctx, at(7));
    if (!payload || !kind || *kind > 3 || !id || !item_id || !subtype || !text || !reasoning ||
        !opaque || !attempts || !PyFloat_CheckExact(at(5)) || !PyBool_Check(at(10)))
        return {};
    return DeliverySlot{0,
                        *payload,
                        0,
                        static_cast<DeliveryKind>(*kind),
                        std::move(*id),
                        std::move(*item_id),
                        std::move(*subtype),
                        PyFloat_AS_DOUBLE(at(5)),
                        std::move(*text),
                        std::move(*reasoning),
                        *opaque,
                        *attempts,
                        at(10) == Py_True};
}
inline PyObject* statistics(DeliveryStats value) {
    auto n = [](std::uint64_t x) { return static_cast<unsigned long long>(x); };
    return history_py_detail::checked(
        Py_BuildValue("(KKKKO)", n(value.revision), n(value.next_sequence), n(value.count),
                      n(value.bytes), value.overflowed ? Py_True : Py_False));
}
inline PyObject* slot_value(py_backend::context_t& ctx, DeliverySlot value) {
    auto n = [](std::uint64_t x) { return static_cast<unsigned long long>(x); };
    auto count = value.text.size() + value.reasoning.size() + value.opaque_bytes;
    return history_py_detail::checked(Py_BuildValue(
        "(KKKiNNNdNNKKOOK)", n(value.sequence), n(value.payload), n(value.version),
        static_cast<int>(value.kind),
        py_backend::converter<std::string>::to(ctx, std::move(value.id)),
        py_backend::converter<std::string>::to(ctx, std::move(value.item_id)),
        py_backend::converter<std::string>::to(ctx, std::move(value.subtype)), value.queued_at,
        py_backend::converter<std::string>::to(ctx, std::move(value.text)),
        py_backend::converter<std::string>::to(ctx, std::move(value.reasoning)),
        n(value.opaque_bytes), n(value.attempts), value.tool_call ? Py_True : Py_False,
        value.merged ? Py_True : Py_False, n(count)));
}
}
template <> struct py_backend::converter<::pal::native_v1::channel::DeliveryLimits> {
    using Value = ::pal::native_v1::channel::DeliveryLimits;
    static optional<Value> from(context_t&, PyObject* raw) {
        if (!PyTuple_CheckExact(raw) || (PyTuple_GET_SIZE(raw) != 2 && PyTuple_GET_SIZE(raw) != 3))
            return {};
        auto items = channel_buffer_py::integer(PyTuple_GET_ITEM(raw, 0)),
             bytes = channel_buffer_py::integer(PyTuple_GET_ITEM(raw, 1));
        if (!items || !bytes)
            return {};
        auto* mode = PyTuple_GET_SIZE(raw) == 3 ? PyTuple_GET_ITEM(raw, 2) : Py_True;
        if (!PyBool_Check(mode))
            return {};
        return Value{*items, *bytes, mode == Py_True};
    }
};
template <> struct py_backend::converter<::pal::native_v1::channel::DeliveryAppend> {
    using Value = ::pal::native_v1::channel::DeliveryAppend;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 4))
            return {};
        auto revision = channel_buffer_py::integer(PyTuple_GET_ITEM(raw, 0));
        auto row = channel_buffer_py::slot(ctx, PyTuple_GET_ITEM(raw, 1));
        if (!revision || !row || !PyBool_Check(PyTuple_GET_ITEM(raw, 2)) ||
            !PyBool_Check(PyTuple_GET_ITEM(raw, 3)))
            return {};
        return Value{*revision, std::move(*row), PyTuple_GET_ITEM(raw, 2) == Py_True,
                     PyTuple_GET_ITEM(raw, 3) == Py_True};
    }
};
template <> struct py_backend::converter<::pal::native_v1::channel::DeliveryIndex> {
    using Value = ::pal::native_v1::channel::DeliveryIndex;
    static optional<Value> from(context_t&, PyObject* raw) {
        auto value = channel_buffer_py::integer(raw);
        return value ? optional<Value>(Value{*value}) : optional<Value>{};
    }
};
template <> struct py_backend::converter<::pal::native_v1::channel::DeliveryRevision> {
    using Value = ::pal::native_v1::channel::DeliveryRevision;
    static optional<Value> from(context_t&, PyObject* raw) {
        auto value = channel_buffer_py::integer(raw);
        return value ? optional<Value>(Value{*value}) : optional<Value>{};
    }
};
template <> struct py_backend::converter<::pal::native_v1::channel::DeliveryRetry> {
    using Value = ::pal::native_v1::channel::DeliveryRetry;
    static optional<Value> from(context_t&, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 2))
            return {};
        auto ticket = channel_buffer_py::integer(PyTuple_GET_ITEM(raw, 0));
        auto* at = PyTuple_GET_ITEM(raw, 1);
        if (!ticket || !*ticket || !PyFloat_CheckExact(at))
            return {};
        return Value{*ticket, PyFloat_AS_DOUBLE(at)};
    }
};
template <> struct py_backend::converter<::pal::native_v1::channel::DeliveryFailureKey> {
    using Value = ::pal::native_v1::channel::DeliveryFailureKey;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        auto key = converter<std::string>::from(ctx, raw);
        return key ? optional<Value>(Value{std::move(*key)}) : optional<Value>{};
    }
};
template <> struct py_backend::converter<::pal::native_v1::channel::DeliveryFailureObservation> {
    using Value = ::pal::native_v1::channel::DeliveryFailureObservation;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 5))
            return {};
        auto at = [raw](int i) { return PyTuple_GET_ITEM(raw, i); };
        auto id = converter<std::string>::from(ctx, at(0)),
             reason = converter<std::string>::from(ctx, at(1));
        if (!id || !reason || !PyFloat_CheckExact(at(2)) || !PyFloat_CheckExact(at(3)) ||
            !PyBool_Check(at(4)))
            return {};
        return Value{std::move(*id), std::move(*reason), PyFloat_AS_DOUBLE(at(2)),
                     PyFloat_AS_DOUBLE(at(3)), at(4) == Py_True};
    }
};
template <> struct py_backend::converter<::pal::native_v1::channel::DeliveryFailureReceipt> {
    static PyObject* to(context_t&, ::pal::native_v1::channel::DeliveryFailureReceipt value) {
        return history_py_detail::checked(
            Py_BuildValue("(iO)", static_cast<int>(value.code), value.emit ? Py_True : Py_False));
    }
};
template <> struct py_backend::converter<::pal::native_v1::channel::DeliverySettlement> {
    using Value = ::pal::native_v1::channel::DeliverySettlement;
    static optional<Value> from(context_t&, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 2))
            return {};
        auto ticket = channel_buffer_py::integer(PyTuple_GET_ITEM(raw, 0));
        if (!ticket || !*ticket || !PyBool_Check(PyTuple_GET_ITEM(raw, 1)))
            return {};
        return Value{*ticket, PyTuple_GET_ITEM(raw, 1) == Py_True};
    }
};
template <> struct py_backend::converter<::pal::native_v1::channel::DeliveryPop> {
    using Value = ::pal::native_v1::channel::DeliveryPop;
    static optional<Value> from(context_t&, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 3))
            return {};
        auto revision = channel_buffer_py::integer(PyTuple_GET_ITEM(raw, 0)),
             sequence = channel_buffer_py::integer(PyTuple_GET_ITEM(raw, 1)),
             version = channel_buffer_py::integer(PyTuple_GET_ITEM(raw, 2));
        if (!revision || !sequence || !version)
            return {};
        return Value{*revision, *sequence, *version};
    }
};
template <> struct py_backend::converter<::pal::native_v1::channel::DeliveryDiscard> {
    using Value = ::pal::native_v1::channel::DeliveryDiscard;
    static optional<Value> from(context_t&, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 2))
            return {};
        auto revision = channel_buffer_py::integer(PyTuple_GET_ITEM(raw, 0));
        auto* rows = PyTuple_GET_ITEM(raw, 1);
        if (!revision || !PyTuple_CheckExact(rows))
            return {};
        Value result{*revision, {}};
        result.sequences.reserve(PyTuple_GET_SIZE(rows));
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(rows); ++i) {
            auto sequence = channel_buffer_py::integer(PyTuple_GET_ITEM(rows, i));
            if (!sequence)
                return {};
            result.sequences.push_back(*sequence);
        }
        return result;
    }
};
template <> struct py_backend::converter<::pal::native_v1::channel::DeliveryTail> {
    static PyObject* to(context_t&, ::pal::native_v1::channel::DeliveryTail value) {
        return history_py_detail::checked(Py_BuildValue(
            "(iNK)", static_cast<int>(value.code), channel_buffer_py::statistics(value.stats),
            static_cast<unsigned long long>(value.payload)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::channel::DeliveryMutation> {
    static PyObject* to(context_t&, ::pal::native_v1::channel::DeliveryMutation value) {
        py_backend::object_ref rows(history_py_detail::checked(PyTuple_New(value.retired.size())),
                                    py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < value.retired.size(); ++i)
            PyTuple_SET_ITEM(
                rows.get(), i,
                history_py_detail::checked(PyLong_FromUnsignedLongLong(value.retired[i])));
        return history_py_detail::checked(Py_BuildValue("(iNN)", static_cast<int>(value.code),
                                                        channel_buffer_py::statistics(value.stats),
                                                        rows.release()));
    }
};
template <> struct py_backend::converter<::pal::native_v1::channel::DeliveryClaimReceipt> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::channel::DeliveryClaimReceipt value) {
        auto* row = value.row ? channel_buffer_py::slot_value(ctx, std::move(*value.row))
                              : Py_NewRef(Py_None);
        return history_py_detail::checked(Py_BuildValue(
            "(iNKN)", static_cast<int>(value.code), channel_buffer_py::statistics(value.stats),
            static_cast<unsigned long long>(value.ticket), row));
    }
};
template <> struct py_backend::converter<::pal::native_v1::channel::DeliveryView> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::channel::DeliveryView value) {
        py_backend::object_ref rows(history_py_detail::checked(PyTuple_New(value.rows.size())),
                                    py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < value.rows.size(); ++i)
            PyTuple_SET_ITEM(rows.get(), i,
                             channel_buffer_py::slot_value(ctx, std::move(value.rows[i])));
        return history_py_detail::checked(Py_BuildValue("(iNN)", static_cast<int>(value.code),
                                                        channel_buffer_py::statistics(value.stats),
                                                        rows.release()));
    }
};
}
