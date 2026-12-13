#pragma once
namespace portal {
template <> struct py_backend::converter<::pal::native_v1::memory::metadata::Receipt> {
    using Value = ::pal::native_v1::memory::metadata::Receipt;
    static PyObject* to(context_t& ctx, Value value) {
        py_backend::object_ref profile(history_py_detail::checked(PyDict_New()),
                                       py_backend::ref_policy::owned);
        for (auto& [name, entry] : value.profile) {
            py_backend::object_ref key(
                history_py_detail::checked(converter<std::string>::to(ctx, name)),
                py_backend::ref_policy::owned);
            py_backend::object_ref item(
                history_py_detail::checked(entry
                                               ? converter<std::string>::to(ctx, std::move(*entry))
                                               : Py_NewRef(Py_None)),
                py_backend::ref_policy::owned);
            if (PyDict_SetItem(profile.get(), key.get(), item.get()) != 0)
                throw py_backend::python_error("native catalogue profile conversion failed");
        }
        return history_py_detail::checked(Py_BuildValue(
            "(iiiiiOONNN)", static_cast<int>(value.stage), value.system, value.sqlite,
            value.cleanup, static_cast<int>(value.extent), value.present ? Py_True : Py_False,
            value.flag ? Py_True : Py_False,
            converter<std::string>::to(ctx, std::move(value.generation)),
            converter<std::string>::to(ctx, std::move(value.provider)), profile.release()));
    }
};
}
