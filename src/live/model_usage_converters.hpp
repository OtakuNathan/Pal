#pragma once
namespace portal {
namespace usage_py_detail {
namespace u = ::pal::native_v1::model::usage;
using catalog_py_detail::text;
using catalog_py_detail::tuple;
inline optional<std::int64_t> signed_value(PyObject* raw) {
    if (!PyLong_CheckExact(raw))
        return {};
    auto value = PyLong_AsLongLong(raw);
    if (PyErr_Occurred()) {
        PyErr_Clear();
        return {};
    }
    return static_cast<std::int64_t>(value);
}
inline optional<double> double_value(PyObject* raw) {
    if (!PyFloat_CheckExact(raw))
        return {};
    return PyFloat_AS_DOUBLE(raw);
}
inline optional<u::Identity> identity(py_backend::context_t& ctx, PyObject* raw) {
    if (!tuple(raw, 3))
        return {};
    auto endpoint = text(ctx, PyTuple_GET_ITEM(raw, 0));
    auto model = text(ctx, PyTuple_GET_ITEM(raw, 1));
    auto provider = text(ctx, PyTuple_GET_ITEM(raw, 2));
    if (!endpoint || !model || !provider)
        return {};
    return u::Identity{std::move(*endpoint), std::move(*model), std::move(*provider)};
}
inline optional<u::Facts> facts(py_backend::context_t& ctx, PyObject* raw) {
    if (!tuple(raw, 12))
        return {};
    std::array<std::int64_t, 6> counters{};
    for (Py_ssize_t i = 0; i < 6; ++i) {
        auto value = signed_value(PyTuple_GET_ITEM(raw, i));
        if (!value)
            return {};
        counters[i] = *value;
    }
    for (auto i : {6, 8, 9})
        if (!PyBool_Check(PyTuple_GET_ITEM(raw, i)))
            return {};
    auto cost = double_value(PyTuple_GET_ITEM(raw, 7));
    auto anomaly = text(ctx, PyTuple_GET_ITEM(raw, 10));
    auto fields = catalog_py_detail::strings(ctx, PyTuple_GET_ITEM(raw, 11));
    if (!cost || !anomaly || !fields)
        return {};
    return u::Facts{counters[0],
                    counters[1],
                    counters[2],
                    counters[3],
                    counters[4],
                    counters[5],
                    PyTuple_GET_ITEM(raw, 6) == Py_True,
                    *cost,
                    PyTuple_GET_ITEM(raw, 8) == Py_True,
                    PyTuple_GET_ITEM(raw, 9) == Py_True,
                    std::move(*anomaly),
                    std::move(*fields)};
}
inline void set(PyObject* mapping, char const* key, PyObject* value) {
    py_backend::object_ref owned(history_py_detail::checked(value), py_backend::ref_policy::owned);
    if (PyDict_SetItemString(mapping, key, owned.get()) != 0)
        throw py_backend::python_error("native usage report conversion failed");
}
inline PyObject* strings(py_backend::context_t& ctx, std::vector<std::string> values) {
    py_backend::object_ref out(history_py_detail::checked(PyList_New(values.size())),
                               py_backend::ref_policy::owned);
    for (std::size_t i = 0; i < values.size(); ++i)
        PyList_SET_ITEM(out.get(), i,
                        history_py_detail::checked(
                            py_backend::converter<std::string>::to(ctx, std::move(values[i]))));
    return out.release();
}
inline PyObject* report(py_backend::context_t& ctx, u::Report value) {
    py_backend::object_ref result(history_py_detail::checked(PyDict_New()),
                                  py_backend::ref_policy::owned);
#define PAL_USAGE_TEXT(field)                                                                      \
    set(result.get(), #field, py_backend::converter<std::string>::to(ctx, std::move(value.field)));
#define PAL_USAGE_UINT(field) set(result.get(), #field, PyLong_FromUnsignedLongLong(value.field));
#define PAL_USAGE_BOOL(field) set(result.get(), #field, PyBool_FromLong(value.field));
#define PAL_USAGE_DOUBLE(field) set(result.get(), #field, PyFloat_FromDouble(value.field));
#define PAL_USAGE_STRINGS(field) set(result.get(), #field, strings(ctx, std::move(value.field)));
#include "pal_native/model_usage_report.def"
#undef PAL_USAGE_TEXT
#undef PAL_USAGE_UINT
#undef PAL_USAGE_BOOL
#undef PAL_USAGE_DOUBLE
#undef PAL_USAGE_STRINGS
    return result.release();
}
inline PyObject* snapshot(py_backend::context_t& ctx, u::Snapshot value) {
    py_backend::object_ref result(history_py_detail::checked(PyDict_New()),
                                  py_backend::ref_policy::owned);
    set(result.get(), "scope", py_backend::converter<std::string>::to(ctx, std::move(value.scope)));
    set(result.get(), "started_at",
        py_backend::converter<std::string>::to(ctx, std::move(value.started_at)));
    py_backend::object_ref total(report(ctx, std::move(value.total)),
                                 py_backend::ref_policy::owned);
    if (PyDict_Update(result.get(), total.get()) != 0)
        throw py_backend::python_error("native usage total conversion failed");
    py_backend::object_ref keepalive(report(ctx, std::move(value.keepalive)),
                                     py_backend::ref_policy::owned);
    set(keepalive.get(), "estimated_cost", PyFloat_FromDouble(value.estimated_keepalive_cost));
    set(result.get(), "keepalive", keepalive.release());
    set(result.get(), "known_cost_including_keepalive", PyFloat_FromDouble(value.known_cost));
    py_backend::object_ref endpoints(
        history_py_detail::checked(PyList_New(value.by_endpoint.size())),
        py_backend::ref_policy::owned);
    for (std::size_t i = 0; i < value.by_endpoint.size(); ++i)
        PyList_SET_ITEM(endpoints.get(), i, report(ctx, std::move(value.by_endpoint[i])));
    set(result.get(), "by_endpoint", endpoints.release());
    return result.release();
}
}
template <> struct py_backend::converter<::pal::native_v1::model::usage::Command> {
    using Value = ::pal::native_v1::model::usage::Command;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        using namespace usage_py_detail;
        if (!PyTuple_CheckExact(raw) || PyTuple_GET_SIZE(raw) < 1)
            return {};
        auto op = history_py_detail::integer(PyTuple_GET_ITEM(raw, 0));
        if (!op)
            return {};
        if (*op == 0 && tuple(raw, 3)) {
            auto scope = text(ctx, PyTuple_GET_ITEM(raw, 1));
            auto stamp = text(ctx, PyTuple_GET_ITEM(raw, 2));
            if (!scope || !stamp)
                return {};
            return Value(u::Configure{std::move(*scope), std::move(*stamp)});
        }
        if (*op == 1 && tuple(raw, 5)) {
            auto id = identity(ctx, PyTuple_GET_ITEM(raw, 1));
            auto usage = facts(ctx, PyTuple_GET_ITEM(raw, 2));
            auto count = signed_value(PyTuple_GET_ITEM(raw, 3));
            if (!id || !usage || !count || !PyBool_Check(PyTuple_GET_ITEM(raw, 4)))
                return {};
            return Value(u::Success{std::move(*id), std::move(*usage), *count,
                                    PyTuple_GET_ITEM(raw, 4) == Py_True});
        }
        if (*op == 2 && tuple(raw, 7)) {
            auto id = identity(ctx, PyTuple_GET_ITEM(raw, 1));
            auto attempt = text(ctx, PyTuple_GET_ITEM(raw, 2));
            auto usage = facts(ctx, PyTuple_GET_ITEM(raw, 5));
            auto estimated = double_value(PyTuple_GET_ITEM(raw, 6));
            if (!id || !attempt || !usage || !estimated ||
                !PyBool_Check(PyTuple_GET_ITEM(raw, 3)) || !PyBool_Check(PyTuple_GET_ITEM(raw, 4)))
                return {};
            return Value(
                u::Attempt{std::move(*id), std::move(*attempt), PyTuple_GET_ITEM(raw, 3) == Py_True,
                           PyTuple_GET_ITEM(raw, 4) == Py_True, std::move(*usage), *estimated});
        }
        if (*op == 3 && tuple(raw, 2)) {
            auto id = identity(ctx, PyTuple_GET_ITEM(raw, 1));
            if (!id)
                return {};
            return Value(u::FailedAttempt{std::move(*id)});
        }
        if (*op == 4 && tuple(raw, 2)) {
            auto endpoint = text(ctx, PyTuple_GET_ITEM(raw, 1));
            if (!endpoint)
                return {};
            return Value(u::FailedRequest{std::move(*endpoint)});
        }
        if (*op == 5 && tuple(raw, 1))
            return Value(u::ReadSnapshot{});
        return {};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::usage::Reply> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::model::usage::Reply value) {
        auto report = value.snapshot ? usage_py_detail::snapshot(ctx, std::move(*value.snapshot))
                                     : Py_NewRef(Py_None);
        return history_py_detail::checked(Py_BuildValue(
            "(iON)", static_cast<int>(value.code), value.accepted ? Py_True : Py_False, report));
    }
};
}
