#pragma once
namespace portal {
template <> struct py_backend::converter<::pal::native_v1::memory::catalogue::Receipt> {
    using Value = ::pal::native_v1::memory::catalogue::Receipt;
    static PyObject* to(context_t& ctx, Value value) {
        auto* head = value.head ? converter<std::string>::to(ctx, std::move(*value.head))
                                : Py_NewRef(Py_None);
        return history_py_detail::checked(Py_BuildValue(
            "(iiiiiON)", static_cast<int>(value.stage), value.system, value.sqlite, value.cleanup,
            static_cast<int>(value.extent), value.wal ? Py_True : Py_False, head));
    }
};
}
