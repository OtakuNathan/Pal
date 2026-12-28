#pragma once
namespace portal {
namespace request_admission_py {
namespace request = ::pal::native_v1::model::role_request_admission;
using role_admission_py::text;
inline std::optional<std::u32string> points(PyObject* raw) {
    if (!PyUnicode_CheckExact(raw))
        return {};
    return role_identity_py::unicode_points(raw);
}
}
template <> struct py_backend::converter<request_admission_py::request::Envelope> {
    using Input = request_admission_py::request::Envelope;
    static optional<Input> from(context_t& ctx, PyObject* raw) {
        using namespace request_admission_py;
        if (!PyTuple_CheckExact(raw) || PyTuple_GET_SIZE(raw) != 6 ||
            !PyTuple_CheckExact(PyTuple_GET_ITEM(raw, 0)) ||
            !PyBool_Check(PyTuple_GET_ITEM(raw, 1)))
            return Input{false};
        auto run = points(PyTuple_GET_ITEM(raw, 2));
        auto attempt = points(PyTuple_GET_ITEM(raw, 3));
        auto observed_run = points(PyTuple_GET_ITEM(raw, 4));
        auto observed_attempt = points(PyTuple_GET_ITEM(raw, 5));
        if (!run || !attempt || !observed_run || !observed_attempt)
            return Input{false};
        Input value{true,
                    {},
                    PyTuple_GET_ITEM(raw, 1) == Py_True,
                    std::move(*run),
                    std::move(*attempt),
                    std::move(*observed_run),
                    std::move(*observed_attempt)};
        auto* keys = PyTuple_GET_ITEM(raw, 0);
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(keys); ++i) {
            auto field = points(PyTuple_GET_ITEM(keys, i));
            if (!field)
                return Input{false};
            value.fields.push_back(std::move(*field));
        }
        return value;
    }
};
template <> struct py_backend::converter<request_admission_py::request::OptionsInput> {
    using Input = request_admission_py::request::OptionsInput;
    static optional<Input> from(context_t& ctx, PyObject* raw) {
        using namespace request_admission_py;
        if (!PyTuple_CheckExact(raw) || PyTuple_GET_SIZE(raw) != 6 ||
            !PyBool_Check(PyTuple_GET_ITEM(raw, 2)) || !PyBool_Check(PyTuple_GET_ITEM(raw, 3)) ||
            !PyBool_Check(PyTuple_GET_ITEM(raw, 4)))
            return Input{false};
        auto id = points(PyTuple_GET_ITEM(raw, 0));
        auto operation = points(PyTuple_GET_ITEM(raw, 1));
        if (!id || !operation)
            return Input{false};
        auto target = history_py_detail::integer(PyTuple_GET_ITEM(raw, 5));
        Input value{true,
                    std::move(*id),
                    std::move(*operation),
                    PyTuple_GET_ITEM(raw, 2) == Py_True,
                    PyTuple_GET_ITEM(raw, 3) == Py_True,
                    PyTuple_GET_ITEM(raw, 4) == Py_True};
        if (target)
            value.target = *target;
        return value;
    }
};
template <> struct py_backend::converter<request_admission_py::request::Options> {
    using Options = request_admission_py::request::Options;
    static PyObject* to(context_t&, Options value) {
        return history_py_detail::checked(Py_BuildValue(
            "(iiNNI)", static_cast<int>(value.code), static_cast<int>(value.operation),
            PyBool_FromLong(value.stream), PyBool_FromLong(value.compact_source), value.target));
    }
};
template <> struct py_backend::converter<request_admission_py::request::Auxiliary> {
    using Input = request_admission_py::request::Auxiliary;
    static optional<Input> from(context_t&, PyObject* raw) {
        using namespace request_admission_py;
        if (!PyTuple_CheckExact(raw) || PyTuple_GET_SIZE(raw) != 6 ||
            !PyBool_Check(PyTuple_GET_ITEM(raw, 1)) || !PyBool_Check(PyTuple_GET_ITEM(raw, 2)) ||
            !PyBool_Check(PyTuple_GET_ITEM(raw, 3)))
            return Input{false};
        auto op = history_py_detail::integer(PyTuple_GET_ITEM(raw, 0));
        auto target = history_py_detail::integer(PyTuple_GET_ITEM(raw, 4));
        if (!op || *op > static_cast<unsigned>(request::Operation::compact_transaction) ||
            !target || *target > UINT32_MAX)
            return Input{false};
        Input result{true,
                     static_cast<request::Operation>(*op),
                     PyTuple_GET_ITEM(raw, 1) == Py_True,
                     PyTuple_GET_ITEM(raw, 2) == Py_True,
                     PyTuple_GET_ITEM(raw, 3) == Py_True,
                     static_cast<std::uint32_t>(*target)};
        auto* capacity = PyTuple_GET_ITEM(raw, 5);
        if (capacity != Py_None) {
            auto number = history_py_detail::integer(capacity);
            if (!number)
                return Input{false};
            result.context = *number;
        }
        return result;
    }
};
template <> struct py_backend::converter<request_admission_py::request::Body> {
    using Input = request_admission_py::request::Body;
    static optional<Input> from(context_t& ctx, PyObject* raw) {
        using namespace request_admission_py;
        if (!PyTuple_CheckExact(raw) || PyTuple_GET_SIZE(raw) != 4)
            return Input{false};
        auto* hint = PyTuple_GET_ITEM(raw, 0);
        auto model = points(PyTuple_GET_ITEM(raw, 1));
        auto requested = text(ctx, PyTuple_GET_ITEM(raw, 2));
        auto ceiling = text(ctx, PyTuple_GET_ITEM(raw, 3));
        if (!model || !requested || !ceiling)
            return Input{false};
        Input result{true, {}, std::move(*model), std::move(*requested), std::move(*ceiling)};
        if (hint != Py_None) {
            auto parsed = points(hint);
            if (!parsed)
                return Input{false};
            result.model_hint = std::move(*parsed);
        }
        return result;
    }
};
template <> struct py_backend::converter<request_admission_py::request::TimeoutInput> {
    using Input = request_admission_py::request::TimeoutInput;
    static optional<Input> from(context_t&, PyObject* raw) {
        if (!PyFloat_CheckExact(raw))
            return Input{false};
        return Input{true, PyFloat_AS_DOUBLE(raw)};
    }
};
template <> struct py_backend::converter<request_admission_py::request::Code> {
    using Code = request_admission_py::request::Code;
    static PyObject* to(context_t&, Code value) {
        return history_py_detail::checked(PyLong_FromLong(static_cast<long>(value)));
    }
};
}
