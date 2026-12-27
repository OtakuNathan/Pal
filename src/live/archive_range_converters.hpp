#pragma once
namespace portal {
namespace archive_range_py_detail {
using namespace ::pal::native_v1::persistence::archive_range;
using catalog_py_detail::text;
using catalog_py_detail::tuple;
inline std::optional<std::int64_t> signed_integer(PyObject* value) {
    if (!PyLong_CheckExact(value))
        return {};
    auto number = PyLong_AsLongLong(value);
    if (PyErr_Occurred()) {
        PyErr_Clear();
        return {};
    }
    return number;
}
inline std::optional<Boundary> boundary(py_backend::context_t& ctx, PyObject* value) {
    if (!tuple(value, 3))
        return {};
    auto* raw = PyTuple_GET_ITEM(value, 0);
    auto anchor = text(ctx, PyTuple_GET_ITEM(value, 1));
    auto* complete = PyTuple_GET_ITEM(value, 2);
    if (!anchor || !PyBool_Check(complete))
        return {};
    Boundary out{{}, std::move(*anchor), complete == Py_True};
    if (raw == Py_None)
        return out;
    if (!tuple(raw, 7))
        return {};
    auto device = history_py_detail::integer(PyTuple_GET_ITEM(raw, 0));
    auto inode = history_py_detail::integer(PyTuple_GET_ITEM(raw, 1));
    auto size = history_py_detail::integer(PyTuple_GET_ITEM(raw, 2));
    auto ms = signed_integer(PyTuple_GET_ITEM(raw, 3)),
         mn = signed_integer(PyTuple_GET_ITEM(raw, 4));
    auto cs = signed_integer(PyTuple_GET_ITEM(raw, 5)),
         cn = signed_integer(PyTuple_GET_ITEM(raw, 6));
    if (!device || !inode || !size || !ms || !mn || !cs || !cn || *mn < 0 || *mn >= 1000000000 ||
        *cn < 0 || *cn >= 1000000000)
        return {};
    out.stamp = Stamp{*device, *inode, *size, *ms, *mn, *cs, *cn};
    return out;
}
inline std::optional<std::vector<Partition>> partitions(py_backend::context_t& ctx,
                                                        PyObject* parts) {
    if (!PyTuple_CheckExact(parts))
        return {};
    std::vector<Partition> out;
    out.reserve(PyTuple_GET_SIZE(parts));
    for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(parts); ++i) {
        auto* part = PyTuple_GET_ITEM(parts, i);
        if (!tuple(part, 4))
            return {};
        auto day = text(ctx, PyTuple_GET_ITEM(part, 0));
        auto base = boundary(ctx, PyTuple_GET_ITEM(part, 1));
        auto digest = text(ctx, PyTuple_GET_ITEM(part, 2));
        auto* content = PyTuple_GET_ITEM(part, 3);
        if (!day || !base || !digest || !PyBytes_CheckExact(content))
            return {};
        out.push_back({std::move(*day), std::move(*base), std::move(*digest),
                       std::string(PyBytes_AS_STRING(content),
                                   static_cast<std::size_t>(PyBytes_GET_SIZE(content)))});
    }
    return out;
}
inline PyObject* boundary_to(py_backend::context_t& ctx, Boundary value) {
    PyObject* stamp = Py_NewRef(Py_None);
    if (value.stamp) {
        auto s = *value.stamp;
        Py_DECREF(stamp);
        stamp = Py_BuildValue("(KKKLLLL)", static_cast<unsigned long long>(s.device),
                              static_cast<unsigned long long>(s.inode),
                              static_cast<unsigned long long>(s.size),
                              static_cast<long long>(s.mseconds), static_cast<long long>(s.mnano),
                              static_cast<long long>(s.cseconds), static_cast<long long>(s.cnano));
    }
    return history_py_detail::checked(Py_BuildValue(
        "(NNO)", stamp, py_backend::converter<std::string>::to(ctx, std::move(value.anchor)),
        value.complete ? Py_True : Py_False));
}
}
template <> struct py_backend::converter<::pal::native_v1::persistence::archive_range::Probe> {
    using Value = ::pal::native_v1::persistence::archive_range::Probe;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        using namespace archive_range_py_detail;
        if (!tuple(raw, 2))
            return {};
        auto root = text(ctx, PyTuple_GET_ITEM(raw, 0)), day = text(ctx, PyTuple_GET_ITEM(raw, 1));
        if (!root || !day)
            return {};
        return Value{std::move(*root), std::move(*day)};
    }
};
template <> struct py_backend::converter<::pal::native_v1::persistence::archive_range::Publish> {
    using Value = ::pal::native_v1::persistence::archive_range::Publish;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        using namespace archive_range_py_detail;
        if (!tuple(raw, 5))
            return {};
        auto root = text(ctx, PyTuple_GET_ITEM(raw, 0)), day = text(ctx, PyTuple_GET_ITEM(raw, 1));
        auto base = boundary(ctx, PyTuple_GET_ITEM(raw, 2));
        auto digest = text(ctx, PyTuple_GET_ITEM(raw, 3));
        auto* content = PyTuple_GET_ITEM(raw, 4);
        if (!root || !day || !base || !digest || !PyBytes_CheckExact(content))
            return {};
        return Value{std::move(*root), std::move(*day), std::move(*base), std::move(*digest),
                     std::string(PyBytes_AS_STRING(content),
                                 static_cast<std::size_t>(PyBytes_GET_SIZE(content)))};
    }
};
template <> struct py_backend::converter<::pal::native_v1::persistence::archive_range::Receipt> {
    using Value = ::pal::native_v1::persistence::archive_range::Receipt;
    static PyObject* to(context_t& ctx, Value value) {
        return history_py_detail::checked(
            Py_BuildValue("(iiiKN)", static_cast<int>(value.code), static_cast<int>(value.extent),
                          value.system, static_cast<unsigned long long>(value.written),
                          archive_range_py_detail::boundary_to(ctx, std::move(value.boundary))));
    }
};

template <>
struct py_backend::converter<::pal::native_v1::persistence::archive_range::PublishBatch> {
    using Value = ::pal::native_v1::persistence::archive_range::PublishBatch;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        using namespace archive_range_py_detail;
        if (!tuple(raw, 2))
            return {};
        auto root = text(ctx, PyTuple_GET_ITEM(raw, 0));
        auto* parts = PyTuple_GET_ITEM(raw, 1);
        auto partitions = archive_range_py_detail::partitions(ctx, parts);
        if (!root || !partitions)
            return {};
        return Value{std::move(*root), std::move(*partitions)};
    }
};
template <>
struct py_backend::converter<::pal::native_v1::persistence::archive_range::CursorProbe> {
    using Value = ::pal::native_v1::persistence::archive_range::CursorProbe;
    static PyObject* to(context_t& ctx, Value value) {
        using Receipt = ::pal::native_v1::persistence::archive_range::Receipt;
        return history_py_detail::checked(
            Py_BuildValue("(NO)", converter<Receipt>::to(ctx, std::move(value.receipt)),
                          value.known ? Py_True : Py_False));
    }
};
template <>
struct py_backend::converter<::pal::native_v1::persistence::archive_range::BatchReceipt> {
    using Value = ::pal::native_v1::persistence::archive_range::BatchReceipt;
    static PyObject* to(context_t& ctx, Value value) {
        using Receipt = ::pal::native_v1::persistence::archive_range::Receipt;
        object_ref joined(history_py_detail::checked(PyTuple_New(value.joined.size())),
                          ref_policy::owned);
        for (std::size_t i = 0; i < value.joined.size(); ++i)
            PyTuple_SET_ITEM(joined.get(), i,
                             converter<Receipt>::to(ctx, std::move(value.joined[i])));
        return history_py_detail::checked(Py_BuildValue(
            "(iKNiN)", static_cast<int>(value.stage), static_cast<unsigned long long>(value.index),
            converter<Receipt>::to(ctx, std::move(value.refusal)), value.cleanup,
            joined.release()));
    }
};
template <>
struct py_backend::converter<::pal::native_v1::persistence::archive_range::MembershipQuery> {
    using Value = ::pal::native_v1::persistence::archive_range::MembershipQuery;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        using namespace archive_range_py_detail;
        if (!tuple(raw, 2))
            return {};
        auto root = text(ctx, PyTuple_GET_ITEM(raw, 0));
        auto* days = PyTuple_GET_ITEM(raw, 1);
        if (!root || !PyTuple_CheckExact(days))
            return {};
        Value out{std::move(*root), {}};
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(days); ++i) {
            auto* group = PyTuple_GET_ITEM(days, i);
            if (!tuple(group, 2))
                return {};
            auto day = text(ctx, PyTuple_GET_ITEM(group, 0));
            auto* keys = PyTuple_GET_ITEM(group, 1);
            if (!day || !PyTuple_CheckExact(keys))
                return {};
            DayMembership part{std::move(*day), {}};
            for (Py_ssize_t j = 0; j < PyTuple_GET_SIZE(keys); ++j) {
                auto* pair = PyTuple_GET_ITEM(keys, j);
                if (!tuple(pair, 2))
                    return {};
                auto source = text(ctx, PyTuple_GET_ITEM(pair, 0)),
                     identity = text(ctx, PyTuple_GET_ITEM(pair, 1));
                if (!source || !identity)
                    return {};
                part.keys.emplace_back(std::move(*source), std::move(*identity));
            }
            out.days.push_back(std::move(part));
        }
        return out;
    }
};
template <>
struct py_backend::converter<::pal::native_v1::persistence::archive_range::MembershipReceipt> {
    using Value = ::pal::native_v1::persistence::archive_range::MembershipReceipt;
    static PyObject* to(context_t& ctx, Value value) {
        using Receipt = ::pal::native_v1::persistence::archive_range::Receipt;
        return history_py_detail::checked(
            Py_BuildValue("(NO)", converter<Receipt>::to(ctx, std::move(value.receipt)),
                          value.covered ? Py_True : Py_False));
    }
};

}
