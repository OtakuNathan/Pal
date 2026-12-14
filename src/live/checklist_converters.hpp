#pragma once
namespace portal {
namespace checklist_py {
namespace c = ::pal::native_v1::checklist;
namespace p = ::pal::native_v1::persistence;
inline PyObject* snapshot(py_backend::context_t& ctx, c::Snapshot value) {
    auto* rows = PyTuple_New(static_cast<Py_ssize_t>(value.plan.size()));
    if (!rows)
        return nullptr;
    Py_ssize_t i = 0;
    for (auto& item : value.plan) {
        auto* row = history_py_detail::checked(Py_BuildValue(
            "(NN)", py_backend::converter<std::string>::to(ctx, std::move(item.step)),
            py_backend::converter<std::string>::to(ctx, std::string(c::spelling(item.status)))));
        if (!row) {
            Py_DECREF(rows);
            return nullptr;
        }
        PyTuple_SET_ITEM(rows, i++, row);
    }
    return history_py_detail::checked(
        Py_BuildValue("(NKNO)", rows, static_cast<unsigned long long>(value.done),
                      py_backend::converter<std::string>::to(ctx, std::move(value.markdown)),
                      value.active ? Py_True : Py_False));
}
inline PyObject* snapshot(py_backend::context_t& ctx, std::optional<c::Snapshot> value) {
    return value ? snapshot(ctx, std::move(*value)) : Py_NewRef(Py_None);
}
template <class T, class F>
PyObject* receipt(py_backend::context_t& ctx, c::Outcome<T> value, F encode) {
    if (auto* failure = std::get_if<c::Failure>(&value))
        return history_py_detail::checked(
            Py_BuildValue("(inO)", static_cast<int>(failure->code) + 1,
                          static_cast<Py_ssize_t>(failure->index), Py_None));
    auto* encoded = encode(ctx, std::get<T>(std::move(value)));
    if (!encoded)
        return nullptr;
    return history_py_detail::checked(
        Py_BuildValue("(inN)", 0, static_cast<Py_ssize_t>(0), encoded));
}
inline constexpr char prepared_name[] = "pal.native.checklist.prepared.v1";
inline void destroy(PyObject* capsule) noexcept {
    auto* prepared = static_cast<c::Prepared*>(PyCapsule_GetPointer(capsule, prepared_name));
    if (prepared)
        delete prepared;
    else
        PyErr_Clear();
}
}
template <> struct py_backend::converter<std::vector<::pal::native_v1::checklist::ProposedItem>> {
    using Value = std::vector<::pal::native_v1::checklist::ProposedItem>;
    static optional<Value> from(context_t& ctx, PyObject* value) {
        if (!PyTuple_CheckExact(value))
            return {};
        Value out;
        out.reserve(static_cast<std::size_t>(PyTuple_GET_SIZE(value)));
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(value); ++i) {
            auto* row = PyTuple_GET_ITEM(value, i);
            if (!PyTuple_CheckExact(row) || PyTuple_GET_SIZE(row) != 2)
                return {};
            auto step = identity_py_detail::text(ctx, PyTuple_GET_ITEM(row, 0)),
                 status = identity_py_detail::text(ctx, PyTuple_GET_ITEM(row, 1));
            if (!step || !status)
                return {};
            out.push_back({std::move(*step), std::move(*status)});
        }
        return out;
    }
};
template <> struct py_backend::converter<::pal::native_v1::persistence::ModuleContribution> {
    using Value = ::pal::native_v1::persistence::ModuleContribution;
    static optional<Value> from(context_t& ctx, PyObject* value) {
        if (!PyTuple_CheckExact(value) || PyTuple_GET_SIZE(value) != 3)
            return {};
        auto id = identity_py_detail::text(ctx, PyTuple_GET_ITEM(value, 0)),
             schema = identity_py_detail::text(ctx, PyTuple_GET_ITEM(value, 1));
        auto* payload = PyTuple_GET_ITEM(value, 2);
        if (!id || !schema || !PyBytes_CheckExact(payload))
            return {};
        auto* start = reinterpret_cast<unsigned char const*>(PyBytes_AS_STRING(payload));
        return Value{
            std::move(*id),
            std::move(*schema),
            {::pal::native_v1::persistence::Bytes(start, start + PyBytes_GET_SIZE(payload))}};
    }
};
template <> struct py_backend::converter<::pal::native_v1::checklist::Prepared> {
    using Value = ::pal::native_v1::checklist::Prepared;
    static optional<Value> from(context_t&, PyObject* value) {
        if (!PyCapsule_IsValid(value, checklist_py::prepared_name))
            return {};
        auto* prepared =
            static_cast<Value*>(PyCapsule_GetPointer(value, checklist_py::prepared_name));
        if (!prepared)
            return {};
        return std::move(*prepared);
    }
    static PyObject* to(context_t&, Value value) {
        auto prepared = std::unique_ptr<Value>(new (std::nothrow) Value(std::move(value)));
        if (!prepared)
            return PyErr_NoMemory();
        auto* result =
            PyCapsule_New(prepared.get(), checklist_py::prepared_name, checklist_py::destroy);
        if (result)
            (void)prepared.release();
        return result;
    }
};
template <>
struct py_backend::converter<
    ::pal::native_v1::checklist::Outcome<::pal::native_v1::checklist::Snapshot>> {
    using Value = ::pal::native_v1::checklist::Outcome<::pal::native_v1::checklist::Snapshot>;
    static PyObject* to(context_t& ctx, Value value) {
        return checklist_py::receipt(ctx, std::move(value), [](auto& c, auto item) {
            return checklist_py::snapshot(c, std::move(item));
        });
    }
};
template <>
struct py_backend::converter<
    ::pal::native_v1::checklist::Outcome<std::optional<::pal::native_v1::checklist::Snapshot>>> {
    using Value =
        ::pal::native_v1::checklist::Outcome<std::optional<::pal::native_v1::checklist::Snapshot>>;
    static PyObject* to(context_t& ctx, Value value) {
        return checklist_py::receipt(ctx, std::move(value), [](auto& c, auto item) {
            return checklist_py::snapshot(c, std::move(item));
        });
    }
};
template <>
struct py_backend::converter<
    ::pal::native_v1::checklist::Outcome<::pal::native_v1::checklist::Marked>> {
    using Value = ::pal::native_v1::checklist::Outcome<::pal::native_v1::checklist::Marked>;
    static PyObject* to(context_t& ctx, Value value) {
        return checklist_py::receipt(ctx, std::move(value), [](auto& c, auto item) {
            return history_py_detail::checked(
                Py_BuildValue("(OOON)", item.changed ? Py_True : Py_False,
                              item.found ? Py_True : Py_False, item.cleared ? Py_True : Py_False,
                              checklist_py::snapshot(c, std::move(item.snapshot))));
        });
    }
};
template <> struct py_backend::converter<::pal::native_v1::checklist::Outcome<bool>> {
    using Value = ::pal::native_v1::checklist::Outcome<bool>;
    static PyObject* to(context_t& ctx, Value value) {
        return checklist_py::receipt(ctx, std::move(value), [](auto&, bool item) {
            return Py_NewRef(item ? Py_True : Py_False);
        });
    }
};
template <>
struct py_backend::converter<
    ::pal::native_v1::checklist::Outcome<::pal::native_v1::checklist::Prepared>> {
    using Value = ::pal::native_v1::checklist::Outcome<::pal::native_v1::checklist::Prepared>;
    static PyObject* to(context_t& ctx, Value value) {
        return checklist_py::receipt(ctx, std::move(value), [](auto& c, auto item) {
            return converter<::pal::native_v1::checklist::Prepared>::to(c, std::move(item));
        });
    }
};
}
