#pragma once
namespace portal {
namespace options_py {
namespace value = ::pal::native_v1::model::mount_options;
inline std::optional<::pal::native_v1::model::replay::Binding> binding(py_backend::context_t& ctx,
                                                                       PyObject* raw) {
    using catalog_py_detail::text;
    if (!catalog_py_detail::tuple(raw, 3))
        return {};
    auto shape = text(ctx, PyTuple_GET_ITEM(raw, 0)),
         endpoint = text(ctx, PyTuple_GET_ITEM(raw, 1)),
         model = text(ctx, PyTuple_GET_ITEM(raw, 2));
    if (!shape || !endpoint || !model)
        return {};
    return ::pal::native_v1::model::replay::Binding{std::move(*shape), std::move(*endpoint),
                                                    std::move(*model)};
}
}
template <> struct py_backend::converter<options_py::value::Input> {
    using Input = options_py::value::Input;
    static optional<Input> from(context_t& ctx, PyObject* raw) {
        using catalog_py_detail::text;
        if (!catalog_py_detail::tuple(raw, 8))
            return Input{false};
        auto options = text(ctx, PyTuple_GET_ITEM(raw, 0));
        auto target = options_py::binding(ctx, PyTuple_GET_ITEM(raw, 1));
        auto origin = text(ctx, PyTuple_GET_ITEM(raw, 2));
        auto* bindings = PyTuple_GET_ITEM(raw, 3);
        auto* aliases = PyTuple_GET_ITEM(raw, 4);
        auto scope = text(ctx, PyTuple_GET_ITEM(raw, 5));
        auto* anthropic = PyTuple_GET_ITEM(raw, 6);
        auto* response = PyTuple_GET_ITEM(raw, 7);
        if (!options || !target || !origin || !PyTuple_CheckExact(bindings) ||
            !PyTuple_CheckExact(aliases) || !scope || !PyBool_Check(anthropic) ||
            !PyBool_Check(response))
            return Input{false};
        Input value{true, std::move(*options), std::move(*origin), std::move(*scope),
                    std::move(*target)};
        value.allow_anthropic_carrier = anthropic == Py_True;
        value.allow_response_carrier = response == Py_True;
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(bindings); ++i) {
            auto part = options_py::binding(ctx, PyTuple_GET_ITEM(bindings, i));
            if (!part)
                return Input{false};
            value.ordered.push_back(std::move(*part));
        }
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(aliases); ++i) {
            auto* pair = PyTuple_GET_ITEM(aliases, i);
            if (!catalog_py_detail::tuple(pair, 2))
                return Input{false};
            auto key = text(ctx, PyTuple_GET_ITEM(pair, 0)),
                 origin = text(ctx, PyTuple_GET_ITEM(pair, 1));
            if (!key || !origin)
                return Input{false};
            value.aliases.emplace_back(std::move(*key), std::move(*origin));
        }
        return value;
    }
};
template <> struct py_backend::converter<options_py::value::Receipt> {
    static PyObject* to(context_t& ctx, options_py::value::Receipt value) {
        return history_py_detail::checked(
            Py_BuildValue("(iN)", static_cast<int>(value.code),
                          converter<std::string>::to(ctx, std::move(value.options))));
    }
};
}
