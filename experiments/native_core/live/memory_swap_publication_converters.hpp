#pragma once
namespace portal {
template <> struct py_backend::converter<::pal::native_v1::memory::publication::Receipt> {
    using Value = ::pal::native_v1::memory::publication::Receipt;
    using Data = ::pal::native_v1::memory::data::Receipt;
    using Journal = ::pal::native_v1::memory::swap::Receipt;
    using Seal = ::pal::native_v1::memory::generation::Receipt;
    static PyObject* to(context_t& ctx, Value value) {
        auto optional_data = [&ctx](std::optional<Data> data) {
            return data ? converter<Data>::to(ctx, std::move(*data)) : Py_NewRef(Py_None);
        };
        return history_py_detail::checked(Py_BuildValue(
            "(iiiiNNNNNN)", static_cast<int>(value.stage), value.system, value.sqlite,
            value.cleanup, converter<Journal>::to(ctx, std::move(value.admission)),
            converter<Journal>::to(ctx, std::move(value.settlement)),
            optional_data(std::move(value.source)), optional_data(std::move(value.candidate)),
            value.seal ? converter<Seal>::to(ctx, std::move(*value.seal)) : Py_NewRef(Py_None),
            converter<std::string>::to(ctx, std::move(value.job))));
    }
};
}
