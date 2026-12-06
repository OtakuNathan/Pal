#pragma once
namespace portal {
namespace endpoint_py_detail {
inline void set(PyObject* mapping, char const* field, PyObject* value) {
  py_backend::object_ref owned(history_py_detail::checked(value), py_backend::ref_policy::owned);
  if(PyDict_SetItemString(mapping, field, owned.get()) != 0) throw py_backend::python_error("native endpoint catalogue conversion failed");
}
inline PyObject* row_to(py_backend::context_t& ctx, ::pal::native_v1::model::endpoints::Row row) {
  py_backend::object_ref result(history_py_detail::checked(PyDict_New()), py_backend::ref_policy::owned);
#define PAL_ENDPOINT_TEXT(field) set(result.get(), #field, py_backend::converter<std::string>::to(ctx, std::move(row.field)));
#define PAL_ENDPOINT_OPTIONAL_TEXT(field)                                                                                                                      \
  set(result.get(), #field, row.field ? py_backend::converter<std::string>::to(ctx, std::move(*row.field)) : Py_NewRef(Py_None));
#define PAL_ENDPOINT_OPTIONAL_INT(field) set(result.get(), #field, row.field ? PyLong_FromLongLong(*row.field) : Py_NewRef(Py_None));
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
    if(!PyBool_Check(value)) return {};
    return Input{value == Py_True};
  }
};
template <> struct py_backend::converter<::pal::native_v1::model::endpoints::Inventory> {
  static PyObject* to(context_t& ctx, ::pal::native_v1::model::endpoints::Inventory value) {
    py_backend::object_ref rows(history_py_detail::checked(PyTuple_New(value.rows.size())), py_backend::ref_policy::owned);
    for(std::size_t i = 0; i < value.rows.size(); ++i) PyTuple_SET_ITEM(rows.get(), i, endpoint_py_detail::row_to(ctx, std::move(value.rows[i])));
    return history_py_detail::checked(Py_BuildValue("(iiNN)", static_cast<int>(value.code), value.sqlite_code,
                                                    py_backend::converter<std::string>::to(ctx, std::move(value.diagnostic)), rows.release()));
  }
};
}
