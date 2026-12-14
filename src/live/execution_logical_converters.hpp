#pragma once
namespace portal {
namespace logical_py_detail {
using namespace ::pal::native_v1::execution::logical;
using ContextT = py_backend::context_t;
// This seam is shared with standalone file workers. It must not depend on
// a resident history/catalog binding or duplicate their business policies.
inline bool tuple(PyObject* value, Py_ssize_t size) noexcept {
    return PyTuple_CheckExact(value) && PyTuple_GET_SIZE(value) == size;
}
inline optional<std::string> text(ContextT& ctx, PyObject* value) {
    if (!PyUnicode_CheckExact(value))
        return {};
    return py_backend::converter<std::string>::from(ctx, value);
}
inline optional<std::uint64_t> integer(PyObject* value) {
    if (!PyLong_CheckExact(value))
        return {};
    auto number = PyLong_AsUnsignedLongLong(value);
    if (PyErr_Occurred()) {
        PyErr_Clear();
        return {};
    }
    return optional<std::uint64_t>(number);
}
inline PyObject* checked(PyObject* value) {
    if (!value)
        throw py_backend::python_error("logical Portal conversion failed");
    return value;
}
template <class T> struct Reader;
template <class T> struct Writer;
template <class T> std::optional<T> read(ContextT& ctx, PyObject* v) {
    return Reader<T>::from(ctx, v);
}
template <class T> PyObject* write(ContextT& ctx, T const& v) {
    return Writer<T>::to(ctx, v);
}
template <> struct Reader<std::string> {
    static std::optional<std::string> from(ContextT& ctx, PyObject* v) {
        auto result = text(ctx, v);
        if (!result)
            return {};
        return std::move(*result);
    }
};
template <> struct Reader<std::uint64_t> {
    static std::optional<std::uint64_t> from(ContextT&, PyObject* v) {
        auto result = integer(v);
        if (!result)
            return {};
        return *result;
    }
};
template <> struct Reader<std::int64_t> {
    static std::optional<std::int64_t> from(ContextT&, PyObject* v) {
        if (!PyLong_CheckExact(v))
            return {};
        auto n = PyLong_AsLongLong(v);
        if (PyErr_Occurred()) {
            PyErr_Clear();
            return {};
        }
        return static_cast<std::int64_t>(n);
    }
};
template <> struct Reader<bool> {
    static std::optional<bool> from(ContextT&, PyObject* v) {
        if (!PyBool_Check(v))
            return {};
        return v == Py_True;
    }
};
template <> struct Reader<SnapshotSource> {
    static std::optional<SnapshotSource> from(ContextT& ctx, PyObject* v) {
        auto b = read<bool>(ctx, v);
        if (!b)
            return {};
        return *b ? SnapshotSource::mutation : SnapshotSource::delivery;
    }
};
template <class... T, std::size_t... I>
std::optional<std::tuple<T...>> fields_impl(ContextT& ctx, PyObject* v, std::index_sequence<I...>) {
    if (!tuple(v, sizeof...(T)))
        return {};
    std::tuple<std::optional<T>...> values{read<T>(ctx, PyTuple_GET_ITEM(v, I))...};
    if (!(std::get<I>(values).has_value() && ...))
        return {};
    return std::tuple<T...>{std::move(*std::get<I>(values))...};
}
template <class... T> std::optional<std::tuple<T...>> fields(ContextT& ctx, PyObject* v) {
    return fields_impl<T...>(ctx, v, std::index_sequence_for<T...>{});
}
template <class T, class... F> std::optional<T> aggregate(ContextT& ctx, PyObject* v) {
    auto values = fields<F...>(ctx, v);
    if (!values)
        return {};
    return std::apply([](auto&&... x) { return T{std::move(x)...}; }, std::move(*values));
}
template <class T> struct Reader<std::vector<T>> {
    static std::optional<std::vector<T>> from(ContextT& ctx, PyObject* v) {
        if (!PyTuple_CheckExact(v))
            return {};
        std::vector<T> result;
        result.reserve(PyTuple_GET_SIZE(v));
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(v); ++i) {
            auto x = read<T>(ctx, PyTuple_GET_ITEM(v, i));
            if (!x)
                return {};
            result.push_back(std::move(*x));
        }
        return result;
    }
};
template <class T> struct Reader<std::optional<T>> {
    static std::optional<std::optional<T>> from(ContextT& ctx, PyObject* v) {
        if (v == Py_None)
            return std::optional<std::optional<T>>{std::in_place, std::nullopt};
        auto x = read<T>(ctx, v);
        if (!x)
            return {};
        return std::optional<T>{std::move(*x)};
    }
};
template <class T, class U> struct Reader<std::pair<T, U>> {
    static std::optional<std::pair<T, U>> from(ContextT& ctx, PyObject* v) {
        return aggregate<std::pair<T, U>, T, U>(ctx, v);
    }
};
template <class... T> struct Reader<std::tuple<T...>> {
    static std::optional<std::tuple<T...>> from(ContextT& ctx, PyObject* v) {
        return fields<T...>(ctx, v);
    }
};
template <class T> struct Reader<std::map<std::string, T, std::less<>>> {
    static std::optional<std::map<std::string, T, std::less<>>> from(ContextT& ctx, PyObject* v) {
        auto items = read<std::vector<std::pair<std::string, T>>>(ctx, v);
        if (!items)
            return {};
        std::map<std::string, T, std::less<>> result;
        for (auto& [k, item] : *items)
            if (!result.emplace(std::move(k), std::move(item)).second)
                return {};
        return result;
    }
};
template <> struct Reader<std::set<std::string, std::less<>>> {
    static std::optional<std::set<std::string, std::less<>>> from(ContextT& ctx, PyObject* v) {
        auto items = read<std::vector<std::string>>(ctx, v);
        if (!items)
            return {};
        return std::set<std::string, std::less<>>(std::make_move_iterator(items->begin()),
                                                  std::make_move_iterator(items->end()));
    }
};
template <> struct Reader<StoreNumber> {
    static std::optional<StoreNumber> from(ContextT& ctx, PyObject* v) {
        auto n = read<std::uint64_t>(ctx, v);
        if (!n)
            return {};
        return StoreNumber{*n};
    }
};
template <> struct Reader<CandidateNumber> {
    static std::optional<CandidateNumber> from(ContextT& ctx, PyObject* v) {
        auto n = read<std::uint64_t>(ctx, v);
        if (!n)
            return {};
        return CandidateNumber{*n};
    }
};
template <> struct Reader<Span> {
    static std::optional<Span> from(ContextT& c, PyObject* v) {
        return aggregate<Span, Line, Line, Line, Line, Line>(c, v);
    }
};
template <> struct Reader<Delivery> {
    static std::optional<Delivery> from(ContextT& c, PyObject* v) {
        return aggregate<Delivery, std::string, std::string, std::string, Line, std::vector<Span>,
                         bool, bool, std::string, std::string, Ranges, std::vector<std::string>>(c,
                                                                                                 v);
    }
};
template <> struct Reader<Begin> {
    static std::optional<Begin> from(ContextT& c, PyObject* v) {
        return aggregate<Begin, std::string, std::string, Turn>(c, v);
    }
};
template <> struct Reader<Context> {
    static std::optional<Context> from(ContextT& c, PyObject* v) {
        return aggregate<Context, std::string, std::string, Turn, Turn>(c, v);
    }
};
template <> struct Reader<BeginTurn> {
    static std::optional<BeginTurn> from(ContextT& c, PyObject* v) {
        return aggregate<BeginTurn, std::string, Begin>(c, v);
    }
};
template <> struct Reader<TurnQuery> {
    static std::optional<TurnQuery> from(ContextT& c, PyObject* v) {
        return aggregate<TurnQuery, std::string, Turn>(c, v);
    }
};
template <> struct Reader<VisibleResults> {
    static std::optional<VisibleResults> from(ContextT& c, PyObject* v) {
        return aggregate<VisibleResults, std::string, std::vector<std::string>>(c, v);
    }
};
template <> struct Reader<FileKey> {
    static std::optional<FileKey> from(ContextT& c, PyObject* v) {
        return aggregate<FileKey, std::string, std::string>(c, v);
    }
};
template <> struct Reader<FileQuery> {
    static std::optional<FileQuery> from(ContextT& c, PyObject* v) {
        return aggregate<FileQuery, std::string, std::string, std::string>(c, v);
    }
};
template <> struct Reader<GrantQuery> {
    static std::optional<GrantQuery> from(ContextT& c, PyObject* v) {
        return aggregate<GrantQuery, FileQuery, std::optional<std::set<std::string, std::less<>>>>(
            c, v);
    }
};
template <> struct Reader<DeliveryRequest> {
    static std::optional<DeliveryRequest> from(ContextT& c, PyObject* v) {
        return aggregate<DeliveryRequest, std::string, std::optional<Delivery>>(c, v);
    }
};
template <> struct Reader<SnapshotRequest> {
    static std::optional<SnapshotRequest> from(ContextT& c, PyObject* v) {
        return aggregate<SnapshotRequest, FileQuery, Line, bool, SnapshotSource>(c, v);
    }
};
template <> struct Reader<RetireResults> {
    static std::optional<RetireResults> from(ContextT& c, PyObject* v) {
        return aggregate<RetireResults, std::string, std::vector<std::string>>(c, v);
    }
};
template <> struct Reader<Snapshot> {
    static std::optional<Snapshot> from(ContextT& c, PyObject* v) {
        return aggregate<Snapshot, std::string, std::string, Line, bool, Turn, Turn,
                         SnapshotSource>(c, v);
    }
};
template <> struct Reader<Lease> {
    static std::optional<Lease> from(ContextT& c, PyObject* v) {
        return aggregate<Lease, std::string, std::string, std::string, Line, Ranges, Ranges,
                         std::vector<std::string>, bool, bool, std::string, std::string, Turn,
                         Fragments>(c, v);
    }
};
template <> struct Reader<SessionData> {
    static std::optional<SessionData> from(ContextT& c, PyObject* v) {
        return aggregate<SessionData, std::string, Turn, Turn,
                         std::map<std::string, Turn, std::less<>>, Snapshots, Leases, bool>(c, v);
    }
};

template <> struct Reader<StateBundle> {
    static std::optional<StateBundle> from(ContextT& c, PyObject* v) {
        return aggregate<StateBundle, StateData, Contexts>(c, v);
    }
};
template <class... T> PyObject* pack(ContextT& ctx, T const&... values) {
    py_backend::object_ref result(logical_py_detail::checked(PyTuple_New(sizeof...(T))),
                                  py_backend::ref_policy::owned);
    std::size_t i = 0;
    (PyTuple_SET_ITEM(result.get(), i++, logical_py_detail::checked(write(ctx, values))), ...);
    return result.release();
}
template <> struct Writer<std::string> {
    static PyObject* to(ContextT& c, std::string const& v) {
        return py_backend::converter<std::string>::to(c, v);
    }
};
template <> struct Writer<std::uint64_t> {
    static PyObject* to(ContextT&, std::uint64_t v) {
        return PyLong_FromUnsignedLongLong(v);
    }
};
template <> struct Writer<std::int64_t> {
    static PyObject* to(ContextT&, std::int64_t v) {
        return PyLong_FromLongLong(v);
    }
};
template <> struct Writer<bool> {
    static PyObject* to(ContextT&, bool v) {
        return PyBool_FromLong(v);
    }
};
template <> struct Writer<SnapshotSource> {
    static PyObject* to(ContextT& c, SnapshotSource v) {
        return write(c, v == SnapshotSource::mutation);
    }
};
template <class T> struct Writer<std::vector<T>> {
    static PyObject* to(ContextT& c, std::vector<T> const& values) {
        py_backend::object_ref result(logical_py_detail::checked(PyTuple_New(values.size())),
                                      py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < values.size(); ++i)
            PyTuple_SET_ITEM(result.get(), i, logical_py_detail::checked(write(c, values[i])));
        return result.release();
    }
};
template <class T> struct Writer<std::optional<T>> {
    static PyObject* to(ContextT& c, std::optional<T> const& v) {
        if (!v) {
            Py_INCREF(Py_None);
            return Py_None;
        }
        return write(c, *v);
    }
};
template <class T, class U> struct Writer<std::pair<T, U>> {
    static PyObject* to(ContextT& c, std::pair<T, U> const& v) {
        return pack(c, v.first, v.second);
    }
};
template <class... T> struct Writer<std::tuple<T...>> {
    static PyObject* to(ContextT& c, std::tuple<T...> const& v) {
        return std::apply([&](auto const&... x) { return pack(c, x...); }, v);
    }
};
template <class T> struct Writer<std::map<std::string, T, std::less<>>> {
    static PyObject* to(ContextT& c, std::map<std::string, T, std::less<>> const& values) {
        py_backend::object_ref result(logical_py_detail::checked(PyTuple_New(values.size())),
                                      py_backend::ref_policy::owned);
        std::size_t i = 0;
        for (auto const& [k, v] : values)
            PyTuple_SET_ITEM(result.get(), i++, logical_py_detail::checked(pack(c, k, v)));
        return result.release();
    }
};
template <> struct Writer<StoreNumber> {
    static PyObject* to(ContextT& c, StoreNumber v) {
        return write(c, v.value);
    }
};
template <> struct Writer<CandidateNumber> {
    static PyObject* to(ContextT& c, CandidateNumber v) {
        return write(c, v.value);
    }
};
template <> struct Writer<Context> {
    static PyObject* to(ContextT& c, Context const& v) {
        return pack(c, v.session, v.input, v.turn, v.retention);
    }
};
template <> struct Writer<Snapshot> {
    static PyObject* to(ContextT& c, Snapshot const& v) {
        return pack(c, v.file_key, v.digest, v.total_lines, v.complete, v.created, v.expires,
                    v.source);
    }
};
template <> struct Writer<Lease> {
    static PyObject* to(ContextT& c, Lease const& v) {
        return pack(c, v.result_id, v.file_key, v.digest, v.total_lines, v.standalone, v.inherited,
                    v.parents, v.empty_file, v.complete_file, v.operation, v.before_digest,
                    v.created, v.fragments);
    }
};
template <> struct Writer<Grant> {
    static PyObject* to(ContextT& c, Grant const& v) {
        return pack(c, v.file_key, v.digest, v.total_lines, v.covered, v.empty_file, v.fragments,
                    v.result_ids);
    }
};
template <> struct Writer<SessionData> {
    static PyObject* to(ContextT& c, SessionData const& v) {
        return pack(c, v.id, v.turn, v.retention, v.inputs, v.snapshots, v.leases, v.retired);
    }
};
template <> struct Writer<StateBundle> {
    static PyObject* to(ContextT& c, StateBundle const& v) {
        return pack(c, v.sessions, v.contexts);
    }
};

}
#define PAL_LOGICAL_READER(T)                                                                      \
    template <> struct py_backend::converter<::pal::native_v1::execution::logical::T> {            \
        static optional<::pal::native_v1::execution::logical::T> from(context_t& ctx,              \
                                                                      PyObject* v) {               \
            auto result =                                                                          \
                logical_py_detail::read<::pal::native_v1::execution::logical::T>(ctx, v);          \
            if (!result)                                                                           \
                return {};                                                                         \
            return optional<::pal::native_v1::execution::logical::T>(std::move(*result));          \
        }                                                                                          \
    };
PAL_LOGICAL_READER(StoreNumber)
PAL_LOGICAL_READER(CandidateNumber)
PAL_LOGICAL_READER(Begin)
PAL_LOGICAL_READER(BeginTurn)
PAL_LOGICAL_READER(TurnQuery)
PAL_LOGICAL_READER(VisibleResults)
PAL_LOGICAL_READER(FileKey)
PAL_LOGICAL_READER(FileQuery)
PAL_LOGICAL_READER(GrantQuery)
PAL_LOGICAL_READER(DeliveryRequest)
PAL_LOGICAL_READER(SnapshotRequest)
PAL_LOGICAL_READER(RetireResults)
PAL_LOGICAL_READER(StateBundle)
#undef PAL_LOGICAL_READER
template <class T> struct py_backend::converter<::pal::native_v1::execution::logical::Receipt<T>> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::execution::logical::Receipt<T> const& v) {
        using namespace ::pal::native_v1::execution::logical;
        if (v.code != Code::ok)
            return logical_py_detail::checked(
                Py_BuildValue("(iO)", static_cast<int>(v.code), Py_None));
        return logical_py_detail::checked(
            Py_BuildValue("(iN)", static_cast<int>(v.code),
                          logical_py_detail::checked(logical_py_detail::write(ctx, v.value))));
    }
};
}
