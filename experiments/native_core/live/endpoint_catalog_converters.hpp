#pragma once
namespace portal {
namespace endpoint_py_detail {
inline void set(PyObject* mapping, char const* field, PyObject* value) {
    py_backend::object_ref owned(history_py_detail::checked(value), py_backend::ref_policy::owned);
    if (PyDict_SetItemString(mapping, field, owned.get()) != 0)
        throw py_backend::python_error("native endpoint catalogue conversion failed");
}
inline PyObject* row_to(py_backend::context_t& ctx, ::pal::native_v1::model::endpoints::Row row) {
    py_backend::object_ref result(history_py_detail::checked(PyDict_New()),
                                  py_backend::ref_policy::owned);
#define PAL_ENDPOINT_TEXT(field)                                                                   \
    set(result.get(), #field, py_backend::converter<std::string>::to(ctx, std::move(row.field)));
#define PAL_ENDPOINT_OPTIONAL_TEXT(field)                                                          \
    set(result.get(), #field,                                                                      \
        row.field ? py_backend::converter<std::string>::to(ctx, std::move(*row.field))             \
                  : Py_NewRef(Py_None));
#define PAL_ENDPOINT_OPTIONAL_INT(field)                                                           \
    set(result.get(), #field, row.field ? PyLong_FromLongLong(*row.field) : Py_NewRef(Py_None));
#define PAL_ENDPOINT_INT(field) set(result.get(), #field, PyLong_FromLongLong(row.field));
#define PAL_ENDPOINT_BOOL(field) set(result.get(), #field, PyBool_FromLong(row.field));
#define PAL_ENDPOINT_JSON(field) PAL_ENDPOINT_TEXT(field)
#include "pal_native/endpoint_catalog_fields.def"
#undef PAL_ENDPOINT_TEXT
#undef PAL_ENDPOINT_OPTIONAL_TEXT
#undef PAL_ENDPOINT_OPTIONAL_INT
#undef PAL_ENDPOINT_INT
#undef PAL_ENDPOINT_BOOL
#undef PAL_ENDPOINT_JSON
    return result.release();
}
}
template <> struct py_backend::converter<::pal::native_v1::model::endpoints::Query> {
    using Input = ::pal::native_v1::model::endpoints::Query;
    static optional<Input> from(context_t&, PyObject* value) {
        if (!PyBool_Check(value))
            return {};
        return Input{value == Py_True};
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::endpoints::Inventory> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::model::endpoints::Inventory value) {
        py_backend::object_ref rows(history_py_detail::checked(PyTuple_New(value.rows.size())),
                                    py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < value.rows.size(); ++i)
            PyTuple_SET_ITEM(rows.get(), i,
                             endpoint_py_detail::row_to(ctx, std::move(value.rows[i])));
        return history_py_detail::checked(
            Py_BuildValue("(iiNN)", static_cast<int>(value.code), value.sqlite_code,
                          py_backend::converter<std::string>::to(ctx, std::move(value.diagnostic)),
                          rows.release()));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::endpoints::RevisionQuery> {
    static optional<::pal::native_v1::model::endpoints::RevisionQuery> from(context_t& ctx,
                                                                            PyObject* value) {
        using namespace ::pal::native_v1::model::endpoints;
        using namespace catalog_py_detail;
        if (!tuple(value, 2))
            return {};
        auto* enabled = PyTuple_GET_ITEM(value, 0);
        auto* known = PyTuple_GET_ITEM(value, 1);
        if (!PyBool_Check(enabled) || !PyTuple_CheckExact(known))
            return {};
        RevisionQuery input{enabled == Py_True, {}};
        input.known.reserve(PyTuple_GET_SIZE(known));
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(known); ++i) {
            auto* row = PyTuple_GET_ITEM(known, i);
            if (!tuple(row, 2))
                return {};
            auto id = text(ctx, PyTuple_GET_ITEM(row, 0));
            auto token = history_py_detail::integer(PyTuple_GET_ITEM(row, 1));
            if (!id || !token)
                return {};
            input.known.push_back({std::move(*id), *token});
        }
        return optional<RevisionQuery>(std::move(input));
    }
};
template <> struct py_backend::converter<::pal::native_v1::model::endpoints::RevisionInventory> {
    static PyObject* to(context_t& ctx,
                        ::pal::native_v1::model::endpoints::RevisionInventory value) {
        using history_py_detail::checked;
        py_backend::object_ref rows(checked(PyTuple_New(value.rows.size())),
                                    py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < value.rows.size(); ++i) {
            auto& row = value.rows[i];
            auto* changed = row.changed ? endpoint_py_detail::row_to(ctx, std::move(*row.changed))
                                        : Py_NewRef(Py_None);
            PyTuple_SET_ITEM(
                rows.get(), i,
                checked(Py_BuildValue(
                    "(NKN)", converter<std::string>::to(ctx, std::move(row.key.endpoint_id)),
                    static_cast<unsigned long long>(row.key.token), changed)));
        }
        return checked(Py_BuildValue("(iiNN)", static_cast<int>(value.code), value.sqlite_code,
                                     converter<std::string>::to(ctx, std::move(value.diagnostic)),
                                     rows.release()));
    }
};

}
