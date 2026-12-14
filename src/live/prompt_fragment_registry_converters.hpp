#pragma once
namespace portal {
template <> struct py_backend::converter<::pal::native_v1::prompt::fragments::MutationReceipt> {
    using Value = ::pal::native_v1::prompt::fragments::MutationReceipt;
    static PyObject* to(context_t& ctx, Value value) {
        return history_py_detail::checked(
            Py_BuildValue("(iNN)", static_cast<int>(value.code),
                          converter<std::string>::to(ctx, std::move(value.owner)),
                          catalog_py_detail::strings_to(ctx, value.removed)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::prompt::fragments::View> {
    using Value = ::pal::native_v1::prompt::fragments::View;
    static PyObject* to(context_t& ctx, Value value) {
        auto* rows = PyTuple_New(value.entries.size());
        if (!rows)
            return nullptr;
        Py_ssize_t i = 0;
        for (auto& entry : value.entries) {
            auto* row = history_py_detail::checked(
                Py_BuildValue("(NN)", converter<std::string>::to(ctx, std::move(entry.provider)),
                              converter<std::string>::to(ctx, std::move(entry.module))));
            if (!row) {
                Py_DECREF(rows);
                return nullptr;
            }
            PyTuple_SET_ITEM(rows, i++, row);
        }
        return history_py_detail::checked(
            Py_BuildValue("(iNN)", static_cast<int>(value.code), rows,
                          catalog_py_detail::strings_to(ctx, value.modules)));
    }
};
}
