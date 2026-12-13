#pragma once
namespace portal {
namespace module_publication_py {
using namespace ::pal::native_v1::kernel::publication;
inline auto integer(PyObject* raw) {
    return history_py_detail::integer(raw);
}
inline PyObject* number(Number value) {
    return history_py_detail::checked(PyLong_FromUnsignedLongLong(value));
}
inline PyObject* text(py_backend::context_t& ctx, std::string value) {
    return history_py_detail::checked(
        py_backend::converter<std::string>::to(ctx, std::move(value)));
}
}
template <> struct py_backend::converter<::pal::native_v1::kernel::publication::Request> {
    using Value = ::pal::native_v1::kernel::publication::Request;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        using namespace module_publication_py;
        if (!catalog_py_detail::tuple(raw, 4))
            return {};
        auto command = integer(PyTuple_GET_ITEM(raw, 0)),
             handle = integer(PyTuple_GET_ITEM(raw, 2)), extra = integer(PyTuple_GET_ITEM(raw, 3));
        auto name = converter<std::string>::from(ctx, PyTuple_GET_ITEM(raw, 1));
        if (!command || *command > 3 || !name || !handle || !extra)
            return {};
        return Value{static_cast<Command>(*command), std::move(*name), *handle, *extra};
    }
};
template <> struct py_backend::converter<::pal::native_v1::kernel::publication::Settlement> {
    using Value = ::pal::native_v1::kernel::publication::Settlement;
    static optional<Value> from(context_t&, PyObject* raw) {
        using namespace module_publication_py;
        if (!catalog_py_detail::tuple(raw, 2))
            return {};
        auto ticket = integer(PyTuple_GET_ITEM(raw, 0));
        auto rows = PyTuple_GET_ITEM(raw, 1);
        if (!ticket || !PyTuple_CheckExact(rows))
            return {};
        Value out{*ticket, {}};
        out.rows.reserve(PyTuple_GET_SIZE(rows));
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(rows); ++i) {
            auto item = PyTuple_GET_ITEM(rows, i);
            if (!catalog_py_detail::tuple(item, 3))
                return {};
            auto id = integer(PyTuple_GET_ITEM(item, 0)),
                 completed = integer(PyTuple_GET_ITEM(item, 1));
            auto failed = PyTuple_GET_ITEM(item, 2);
            if (!id || !completed || !PyBool_Check(failed))
                return {};
            out.rows.push_back({*id, *completed, failed == Py_True});
        }
        return out;
    }
};
template <> struct py_backend::converter<::pal::native_v1::kernel::publication::Plan> {
    static PyObject* to(context_t&, ::pal::native_v1::kernel::publication::Plan value) {
        using namespace module_publication_py;
        py_backend::object_ref rows(history_py_detail::checked(PyTuple_New(value.steps.size())),
                                    py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < value.steps.size(); ++i) {
            auto const& step = value.steps[i];
            py_backend::object_ref effects(
                history_py_detail::checked(PyTuple_New(step.effects.size())),
                py_backend::ref_policy::owned);
            for (std::size_t j = 0; j < step.effects.size(); ++j) {
                auto const& effect = step.effects[j];
                PyTuple_SET_ITEM(effects.get(), j,
                                 history_py_detail::checked(Py_BuildValue(
                                     "(iNN)", static_cast<int>(effect.kind),
                                     number(effect.observer), number(effect.handle))));
            }
            PyTuple_SET_ITEM(rows.get(), i,
                             history_py_detail::checked(Py_BuildValue("(NNN)", number(step.id),
                                                                      number(step.observer_owner),
                                                                      effects.release())));
        }
        return history_py_detail::checked(Py_BuildValue("(iiNN)", static_cast<int>(value.code),
                                                        static_cast<int>(value.kind),
                                                        number(value.ticket), rows.release()));
    }
};
template <> struct py_backend::converter<::pal::native_v1::kernel::publication::View> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::kernel::publication::View value) {
        using namespace module_publication_py;
        py_backend::object_ref handles(
            history_py_detail::checked(PyTuple_New(value.handles.size())),
            py_backend::ref_policy::owned);
        py_backend::object_ref observers(
            history_py_detail::checked(PyTuple_New(value.observers.size())),
            py_backend::ref_policy::owned);
        py_backend::object_ref retained(
            history_py_detail::checked(PyTuple_New(value.retained.size())),
            py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < value.handles.size(); ++i) {
            auto row = std::move(value.handles[i]);
            PyTuple_SET_ITEM(handles.get(), i,
                             history_py_detail::checked(
                                 Py_BuildValue("(NNN)", text(ctx, std::move(row.name)),
                                               number(row.handle), number(row.admission))));
        }
        for (std::size_t i = 0; i < value.observers.size(); ++i) {
            auto row = std::move(value.observers[i]);
            PyTuple_SET_ITEM(
                observers.get(), i,
                history_py_detail::checked(Py_BuildValue("(NNN)", text(ctx, std::move(row.name)),
                                                         number(row.owner), number(row.observer))));
        }
        for (std::size_t i = 0; i < value.retained.size(); ++i)
            PyTuple_SET_ITEM(retained.get(), i, number(value.retained[i]));
        return history_py_detail::checked(Py_BuildValue(
            "(iNNNNN)", static_cast<int>(value.code), handles.release(), observers.release(),
            catalog_py_detail::strings_to(ctx, value.pending_publications),
            catalog_py_detail::strings_to(ctx, value.pending_subscriptions), retained.release()));
    }
};
}
