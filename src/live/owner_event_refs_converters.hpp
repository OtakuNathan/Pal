#pragma once
namespace portal {
template <> struct py_backend::converter<::pal::native_v1::control::EventIngress> {
    using Input = ::pal::native_v1::control::EventIngress;
    static optional<Input> from(context_t& ctx, PyObject* value) {
        if (!catalog_py_detail::tuple(value, 5))
            return {};
        auto kind = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(value, 0));
        auto origin = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(value, 1));
        auto* direct = PyTuple_GET_ITEM(value, 2);
        auto* channel = PyTuple_GET_ITEM(value, 3);
        auto* action = PyTuple_GET_ITEM(value, 4);
        if (!kind || !origin || !PyBool_Check(direct) || !PyBool_Check(channel) ||
            !PyBool_Check(action))
            return {};
        return Input{std::move(*kind), std::move(*origin), direct == Py_True, channel == Py_True,
                     action == Py_True};
    }
};
template <> struct py_backend::converter<::pal::native_v1::control::IngressClassification> {
    static PyObject* to(context_t&, ::pal::native_v1::control::IngressClassification value) {
        return history_py_detail::checked(Py_BuildValue("(iO)", static_cast<int>(value.kind),
                                                        value.admitted ? Py_True : Py_False));
    }
};
template <> struct py_backend::converter<::pal::native_v1::control::IngressReference> {
    static PyObject* to(context_t&, ::pal::native_v1::control::IngressReference value) {
        return history_py_detail::checked(
            Py_BuildValue("(KiO)", static_cast<unsigned long long>(value.reference),
                          static_cast<int>(value.classification.kind),
                          value.classification.admitted ? Py_True : Py_False));
    }
};
}
