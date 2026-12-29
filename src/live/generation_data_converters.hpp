#pragma once
namespace portal {
template <> struct py_backend::converter<::pal::native_v1::memory::data::Cursor> {
    using Value = ::pal::native_v1::memory::data::Cursor;
    static optional<Value> from(context_t&, PyObject* raw) {
        auto value = history_py_detail::integer(raw);
        if (!value)
            return {};
        return Value{*value};
    }
};

template <> struct py_backend::converter<::pal::native_v1::memory::data::Receipt> {
    using Value = ::pal::native_v1::memory::data::Receipt;
    static PyObject* to(context_t& ctx, Value value) {
        py_backend::object_ref documents(
            history_py_detail::checked(PyTuple_New(value.documents.size())),
            py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < value.documents.size(); ++i)
            PyTuple_SET_ITEM(documents.get(), i,
                             history_py_detail::checked(
                                 converter<std::string>::to(ctx, std::move(value.documents[i]))));
        return history_py_detail::checked(Py_BuildValue(
            "(iiiiiiiOKNNN)", static_cast<int>(value.stage), value.system, value.sqlite,
            value.crypto, value.cleanup, static_cast<int>(value.candidate),
            static_cast<int>(value.catalogue), value.created ? Py_True : Py_False,
            static_cast<unsigned long long>(value.cursor),
            converter<std::string>::to(ctx, std::move(value.digest)),
            converter<std::string>::to(ctx, std::move(value.table)), documents.release()));
    }
};
}
