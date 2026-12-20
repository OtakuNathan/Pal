#pragma once
namespace portal {
template <> struct py_backend::converter<::pal::native_v1::control::ExplicitCommand> {
    using Input = ::pal::native_v1::control::ExplicitCommand;
    static optional<Input> from(context_t& ctx, PyObject* value) {
        if (!catalog_py_detail::tuple(value, 3))
            return {};
        auto name = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(value, 0));
        auto arguments = catalog_py_detail::strings(ctx, PyTuple_GET_ITEM(value, 1));
        auto raw = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(value, 2));
        if (!name || !arguments || !raw)
            return {};
        return Input{std::move(*name), std::move(*arguments), std::move(*raw)};
    }
};
template <> struct py_backend::converter<::pal::native_v1::control::CommandLexeme> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::control::CommandLexeme value) {
        if (!value.present) {
            Py_RETURN_NONE;
        }
        // Names are ASCII in the registration contract; the native lexer handles
        // that path entirely. Preserve interpreter Unicode casing for unknown
        // input without a second Unicode database or any Python routing policy.
        using history_py_detail::checked;
        py_backend::object_ref name(
            checked(PyUnicode_FromStringAndSize(value.name.data(),
                                                static_cast<Py_ssize_t>(value.name.size()))),
            py_backend::ref_policy::owned);
        if (!PyUnicode_IS_ASCII(name.get()))
            name =
                py_backend::object_ref(checked(PyObject_CallMethod(name.get(), "lower", nullptr)),
                                       py_backend::ref_policy::owned);
        py_backend::object_ref arguments(catalog_py_detail::strings_to(ctx, value.arguments),
                                         py_backend::ref_policy::owned);
        py_backend::object_ref raw(
            checked(PyUnicode_FromStringAndSize(value.raw.data(),
                                                static_cast<Py_ssize_t>(value.raw.size()))),
            py_backend::ref_policy::owned);
        return checked(Py_BuildValue("(OOO)", name.get(), arguments.get(), raw.get()));
    }
};
}
