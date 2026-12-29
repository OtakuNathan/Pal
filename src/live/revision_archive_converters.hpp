#pragma once
namespace portal {
template <> struct py_backend::converter<::pal::native_v1::memory::revision_archive::Receipt> {
    using Value = ::pal::native_v1::memory::revision_archive::Receipt;
    static PyObject* to(context_t& ctx, Value value) {
        py_backend::object_ref rows(history_py_detail::checked(PyTuple_New(value.rows.size())),
                                    py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < value.rows.size(); ++i)
            PyTuple_SET_ITEM(rows.get(), i,
                             history_py_detail::checked(
                                 converter<std::string>::to(ctx, std::move(value.rows[i]))));
        return history_py_detail::checked(
            Py_BuildValue("(iiiiiN)", static_cast<int>(value.stage), value.system, value.sqlite,
                          value.cleanup, static_cast<int>(value.extent), rows.release()));
    }
};
}
