#pragma once
namespace portal {
template <> struct py_backend::converter<::pal::native_v1::security::ArchiveRedaction> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::security::ArchiveRedaction value) {
        using Failure = ::pal::native_v1::security::ArchiveRedactionFailure;
        if (auto* failure = std::get_if<Failure>(&value))
            return history_py_detail::checked(
                Py_BuildValue("(iO)", static_cast<int>(*failure) + 1, Py_None));
        return history_py_detail::checked(Py_BuildValue(
            "(iN)", 0,
            py_backend::converter<std::string>::to(ctx, std::move(std::get<std::string>(value)))));
    }
};
}
