#pragma once
namespace portal {
template <> struct py_backend::converter<::pal::native_v1::history::checkpoint::Validated> {
    static PyObject* to(context_t& ctx,
                        ::pal::native_v1::history::checkpoint::Validated const& value) {
        auto string = [&](std::string const& body) {
            return history_py_detail::checked(converter<std::string>::to(ctx, body));
        };
        return history_py_detail::checked(
            Py_BuildValue("(iNNNN)", static_cast<int>(value.code), string(value.diagnostic),
                          string(value.summary), string(value.payload), string(value.rendered)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::memory::proposal::Receipt> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::memory::proposal::Receipt value) {
        return history_py_detail::checked(
            Py_BuildValue("(iNN)", static_cast<int>(value.code),
                          converter<std::string>::to(ctx, std::move(value.candidates)),
                          converter<std::string>::to(ctx, std::move(value.diagnostics))));
    }
};
}
