#pragma once
namespace portal {
template <> struct py_backend::converter<::pal::native_v1::control::SelectionIdentity> {
    using Input = ::pal::native_v1::control::SelectionIdentity;
    static optional<Input> from(context_t& ctx, PyObject* value) {
        if (!catalog_py_detail::tuple(value, 5))
            return {};
        auto source = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(value, 0));
        auto target = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(value, 1));
        auto level = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(value, 2));
        auto digest = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(value, 3));
        auto generation = history_py_detail::integer(PyTuple_GET_ITEM(value, 4));
        if (!source || !target || !level || !digest || !generation)
            return {};
        return Input{std::move(*source), std::move(*target), std::move(*level), std::move(*digest),
                     *generation};
    }
};
template <> struct py_backend::converter<::pal::native_v1::control::SelectionConfiguration> {
    using Input = ::pal::native_v1::control::SelectionConfiguration;
    static optional<Input> from(context_t& ctx, PyObject* value) {
        if (!catalog_py_detail::tuple(value, 3))
            return {};
        auto active = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(value, 0));
        auto digest = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(value, 1));
        auto generation = history_py_detail::integer(PyTuple_GET_ITEM(value, 2));
        if (!active || !digest || !generation)
            return {};
        return Input{std::move(*active), std::move(*digest), *generation};
    }
};
template <> struct py_backend::converter<::pal::native_v1::control::SelectionEffect> {
    using Input = ::pal::native_v1::control::SelectionEffect;
    static optional<Input> from(context_t&, PyObject* value) {
        auto event = history_py_detail::integer(value);
        if (!event || *event > 6)
            return {};
        return static_cast<Input>(*event);
    }
};
template <> struct py_backend::converter<::pal::native_v1::control::SelectionReceipt> {
    static PyObject* to(context_t&, ::pal::native_v1::control::SelectionReceipt value) {
        return history_py_detail::checked(Py_BuildValue(
            "(iOOOO)", static_cast<int>(value.code), value.access_rearmed ? Py_True : Py_False,
            value.transport_retired ? Py_True : Py_False,
            value.settings_committed ? Py_True : Py_False, value.published ? Py_True : Py_False));
    }
};
template <> struct py_backend::converter<::pal::native_v1::control::SwitchAdviceInput> {
    using Input = ::pal::native_v1::control::SwitchAdviceInput;
    static optional<Input> from(context_t& ctx, PyObject* value) {
        if (!catalog_py_detail::tuple(value, 9))
            return {};
        auto source = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(value, 0));
        auto target = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(value, 1));
        for (Py_ssize_t i = 2; i < 6; ++i)
            if (!PyBool_Check(PyTuple_GET_ITEM(value, i)))
                return {};
        auto budget = history_py_detail::integer(PyTuple_GET_ITEM(value, 6));
        auto fixed = history_py_detail::integer(PyTuple_GET_ITEM(value, 7));
        auto reserved = history_py_detail::integer(PyTuple_GET_ITEM(value, 8));
        if (!source || !target || !budget || !fixed || !reserved)
            return {};
        return Input{std::move(*source),
                     std::move(*target),
                     PyTuple_GET_ITEM(value, 2) == Py_True,
                     PyTuple_GET_ITEM(value, 3) == Py_True,
                     PyTuple_GET_ITEM(value, 4) == Py_True,
                     PyTuple_GET_ITEM(value, 5) == Py_True,
                     *budget,
                     *fixed,
                     *reserved};
    }
};
template <> struct py_backend::converter<::pal::native_v1::control::SwitchAdviceReceipt> {
    static PyObject* to(context_t&, ::pal::native_v1::control::SwitchAdviceReceipt value) {
        return history_py_detail::checked(
            Py_BuildValue("(OOKK)", value.fixed_fits ? Py_True : Py_False,
                          value.compact_required ? Py_True : Py_False,
                          static_cast<unsigned long long>(value.history_budget),
                          static_cast<unsigned long long>(value.reserved_output)));
    }
};
}
