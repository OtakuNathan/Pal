#pragma once
namespace portal {
namespace role_recall_py = ::pal::native_v1::history::role_recall;
template <> struct py_backend::converter<role_recall_py::Batch> {
    using Value = role_recall_py::Batch;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        if (!PyTuple_CheckExact(raw))
            return {};
        Value result;
        const auto size = PyTuple_GET_SIZE(raw);
        result.entries.reserve(static_cast<std::size_t>(size));
        for (Py_ssize_t i = 0; i < size; ++i) {
            auto* row = PyTuple_GET_ITEM(raw, i);
            if (!PyTuple_CheckExact(row) || PyTuple_GET_SIZE(row) != 5)
                return {};
            std::array<std::string, 5> fields;
            for (Py_ssize_t j = 0; j < 5; ++j) {
                auto value = converter<std::string>::from(ctx, PyTuple_GET_ITEM(row, j));
                if (!value)
                    return {};
                fields[static_cast<std::size_t>(j)] = std::move(*value);
            }
            result.entries.push_back({std::move(fields[0]), std::move(fields[1]),
                                      std::move(fields[2]), std::move(fields[3]),
                                      std::move(fields[4])});
        }
        return result;
    }
};
template <> struct py_backend::converter<role_recall_py::Identities> {
    using Value = role_recall_py::Identities;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        if (!PyTuple_CheckExact(raw))
            return {};
        Value result;
        const auto size = PyTuple_GET_SIZE(raw);
        result.values.reserve(static_cast<std::size_t>(size));
        for (Py_ssize_t i = 0; i < size; ++i) {
            auto value = converter<std::string>::from(ctx, PyTuple_GET_ITEM(raw, i));
            if (!value)
                return {};
            result.values.push_back(std::move(*value));
        }
        return result;
    }
};
template <> struct py_backend::converter<role_recall_py::CountReceipt> {
    static PyObject* to(context_t&, role_recall_py::CountReceipt value) {
        return history_py_detail::checked(Py_BuildValue(
            "(iK)", static_cast<int>(value.code), static_cast<unsigned long long>(value.count)));
    }
};
template <> struct py_backend::converter<role_recall_py::RowsReceipt> {
    static PyObject* to(context_t& ctx, role_recall_py::RowsReceipt value) {
        py_backend::object_ref rows(
            history_py_detail::checked(PyTuple_New(static_cast<Py_ssize_t>(value.rows.size()))),
            py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < value.rows.size(); ++i) {
            auto& [identity, ref] = value.rows[i];
            py_backend::object_ref key(
                history_py_detail::checked(converter<std::string>::to(ctx, std::move(identity))),
                py_backend::ref_policy::owned);
            py_backend::object_ref source(
                history_py_detail::checked(converter<std::string>::to(ctx, std::move(ref))),
                py_backend::ref_policy::owned);
            PyTuple_SET_ITEM(
                rows.get(), static_cast<Py_ssize_t>(i),
                history_py_detail::checked(Py_BuildValue("(NN)", key.release(), source.release())));
        }
        return history_py_detail::checked(
            Py_BuildValue("(iN)", static_cast<int>(value.code), rows.release()));
    }
};
template <> struct py_backend::converter<role_recall_py::SourcesReceipt> {
    static PyObject* to(context_t& ctx, role_recall_py::SourcesReceipt value) {
        py_backend::object_ref refs(
            history_py_detail::checked(PyTuple_New(static_cast<Py_ssize_t>(value.sources.size()))),
            py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < value.sources.size(); ++i)
            PyTuple_SET_ITEM(refs.get(), static_cast<Py_ssize_t>(i),
                             history_py_detail::checked(
                                 converter<std::string>::to(ctx, std::move(value.sources[i]))));
        return history_py_detail::checked(
            Py_BuildValue("(iN)", static_cast<int>(value.code), refs.release()));
    }
};
}
