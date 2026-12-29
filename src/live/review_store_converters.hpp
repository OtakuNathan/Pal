#pragma once
namespace portal {
template <> struct py_backend::converter<::pal::native_v1::memory::review::Open> {
    using Value = ::pal::native_v1::memory::review::Open;
    static optional<Value> from(context_t&, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 3))
            return {};
        auto* path = PyTuple_GET_ITEM(raw, 0);
        auto* ephemeral = PyTuple_GET_ITEM(raw, 1);
        auto* read_only = PyTuple_GET_ITEM(raw, 2);
        if (!PyBytes_CheckExact(path) || !PyBool_Check(ephemeral) || !PyBool_Check(read_only))
            return {};
        return Value{
            std::string(PyBytes_AS_STRING(path), static_cast<std::size_t>(PyBytes_GET_SIZE(path))),
            ephemeral == Py_True, read_only == Py_True};
    }
};
template <> struct py_backend::converter<::pal::native_v1::memory::review::Command> {
    using Value = ::pal::native_v1::memory::review::Command;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        namespace r = ::pal::native_v1::memory::review;
        if (!PyTuple_CheckExact(raw) || PyTuple_GET_SIZE(raw) < 1)
            return {};
        auto kind = history_py_detail::integer(PyTuple_GET_ITEM(raw, 0));
        if (!kind || *kind > 10)
            return {};
        if (*kind == 0 || *kind == 6) {
            if (PyTuple_GET_SIZE(raw) != 3)
                return {};
            auto operation = history_py_detail::integer(PyTuple_GET_ITEM(raw, 1));
            auto sequence = history_py_detail::integer(PyTuple_GET_ITEM(raw, 2));
            if (!operation || !sequence)
                return {};
            return *kind == 0 ? Value{r::Begin{*operation, *sequence}}
                              : Value{r::Inspect{*operation, *sequence}};
        }
        if (*kind == 7 || *kind == 8) {
            if (PyTuple_GET_SIZE(raw) != 2)
                return {};
            auto request = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 1));
            if (!request)
                return {};
            return *kind == 7 ? Value{r::Enter{std::move(*request)}}
                              : Value{r::InspectOperation{std::move(*request)}};
        }
        if (*kind == 9) {
            if (PyTuple_GET_SIZE(raw) != 2)
                return {};
            auto operation = history_py_detail::integer(PyTuple_GET_ITEM(raw, 1));
            if (!operation)
                return {};
            return Value{r::Leave{*operation}};
        }
        if (*kind == 10)
            return PyTuple_GET_SIZE(raw) == 1 ? optional<Value>{Value{r::Close{}}}
                                              : optional<Value>{};
        constexpr Py_ssize_t sizes[]{0, 3, 2, 6, 5, 3};
        if (PyTuple_GET_SIZE(raw) != sizes[*kind])
            return {};
        auto ticket = history_py_detail::integer(PyTuple_GET_ITEM(raw, 1));
        if (!ticket)
            return {};
        if (*kind == 2)
            return Value{r::List{*ticket}};
        if (*kind == 5) {
            auto* flag = PyTuple_GET_ITEM(raw, 2);
            if (!PyBool_Check(flag))
                return {};
            return Value{r::Finish{*ticket, flag == Py_True}};
        }
        auto batch = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 2));
        if (!batch)
            return {};
        if (*kind == 1)
            return Value{r::Read{*ticket, std::move(*batch)}};
        if (*kind == 3) {
            auto hash = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 3));
            auto state = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 4));
            auto updated = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 5));
            if (!hash || !state || !updated)
                return {};
            return Value{r::Insert{
                *ticket,
                {std::move(*batch), std::move(*hash), std::move(*state), std::move(*updated)}}};
        }
        auto state = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 3));
        auto updated = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 4));
        if (!state || !updated)
            return {};
        return Value{r::Save{*ticket, std::move(*batch), std::move(*state), std::move(*updated)}};
    }
};
template <> struct py_backend::converter<::pal::native_v1::memory::review::Status> {
    static PyObject* to(context_t&, ::pal::native_v1::memory::review::Status value) {
        return history_py_detail::checked(Py_BuildValue("(iiii)", static_cast<int>(value.code),
                                                        value.sqlite_code, value.cleanup_code,
                                                        static_cast<int>(value.extent)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::memory::review::Reply> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::memory::review::Reply value) {
        py_backend::object_ref rows(history_py_detail::checked(PyTuple_New(value.rows.size())),
                                    py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < value.rows.size(); ++i) {
            auto row = std::move(value.rows[i]);
            PyTuple_SET_ITEM(rows.get(), i,
                             history_py_detail::checked(Py_BuildValue(
                                 "(NNNN)", converter<std::string>::to(ctx, std::move(row.batch)),
                                 converter<std::string>::to(ctx, std::move(row.source_hash)),
                                 converter<std::string>::to(ctx, std::move(row.state)),
                                 converter<std::string>::to(ctx, std::move(row.updated_at)))));
        }
        return history_py_detail::checked(Py_BuildValue(
            "(NKN)", converter<::pal::native_v1::memory::review::Status>::to(ctx, value.status),
            static_cast<unsigned long long>(value.ticket), rows.release()));
    }
};
}
