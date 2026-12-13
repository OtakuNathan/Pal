#pragma once
namespace portal {
namespace config_py_detail {
inline void set(PyObject* mapping, char const* key, PyObject* value) {
    py_backend::object_ref owned(history_py_detail::checked(value), py_backend::ref_policy::owned);
    if (PyDict_SetItemString(mapping, key, owned.get()) != 0)
        throw py_backend::python_error("native configuration conversion failed");
}
inline PyObject* floats(std::vector<double> values) {
    py_backend::object_ref result(history_py_detail::checked(PyTuple_New(values.size())),
                                  py_backend::ref_policy::owned);
    for (std::size_t i = 0; i < values.size(); ++i)
        PyTuple_SET_ITEM(result.get(), i,
                         history_py_detail::checked(PyFloat_FromDouble(values[i])));
    return result.release();
}
inline PyObject* fields(py_backend::context_t& ctx, ::pal::native_v1::config::RuntimeConfig value) {
    py_backend::object_ref result(history_py_detail::checked(PyDict_New()),
                                  py_backend::ref_policy::owned);
#define PAL_CONFIG_INT(section, key, field, initial)                                               \
    set(result.get(), #field, PyLong_FromLongLong(value.field));
#define PAL_CONFIG_FLOAT(section, key, field, initial)                                             \
    set(result.get(), #field, PyFloat_FromDouble(value.field));
#define PAL_CONFIG_TEXT(section, key, field, initial)                                              \
    set(result.get(), #field, py_backend::converter<std::string>::to(ctx, std::move(value.field)));
#define PAL_CONFIG_SCHEDULE(section, key, field, ...)                                              \
    set(result.get(), #field, floats(std::move(value.field)));
#define PAL_CONFIG_URLS(section, key, legacy, field)                                               \
    set(result.get(), #field, catalog_py_detail::strings_to(ctx, value.field));
#include "pal_native/runtime_config_fields.def"
#undef PAL_CONFIG_INT
#undef PAL_CONFIG_FLOAT
#undef PAL_CONFIG_TEXT
#undef PAL_CONFIG_SCHEDULE
#undef PAL_CONFIG_URLS
    return result.release();
}
}
template <> struct py_backend::converter<::pal::native_v1::config::LoadReceipt> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::config::LoadReceipt value) {
        py_backend::object_ref diagnostics(
            history_py_detail::checked(PyTuple_New(value.diagnostics.size())),
            py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < value.diagnostics.size(); ++i) {
            auto issue = std::move(value.diagnostics[i]);
            PyTuple_SET_ITEM(
                diagnostics.get(), i,
                history_py_detail::checked(Py_BuildValue(
                    "(Ni)", py_backend::converter<std::string>::to(ctx, std::move(issue.field)),
                    static_cast<int>(issue.code))));
        }
        return history_py_detail::checked(Py_BuildValue(
            "(iIINN)", static_cast<int>(value.code), static_cast<unsigned>(value.line),
            static_cast<unsigned>(value.column),
            config_py_detail::fields(ctx, std::move(value.value)), diagnostics.release()));
    }
};
}
