#pragma once
namespace portal {
namespace execution_py_detail {
using namespace ::pal::native_v1::execution;
inline PyObject* diagnostic(py_backend::context_t& ctx, Outcome const& value) {
    return py_backend::converter<std::string>::to(ctx, std::string(value.diagnostic));
}
inline bool tuple(PyObject* v, Py_ssize_t n) noexcept {
    return PyTuple_CheckExact(v) && PyTuple_GET_SIZE(v) == n;
}
}
template <> struct py_backend::converter<::pal::native_v1::execution::Manifest> {
    static optional<::pal::native_v1::execution::Manifest> from(context_t& ctx, PyObject* value) {
        using namespace ::pal::native_v1::execution;
        if (!execution_py_detail::tuple(value, 3))
            return {};
        auto generation = history_py_detail::integer(PyTuple_GET_ITEM(value, 0));
        auto* aliases = PyTuple_GET_ITEM(value, 1);
        auto* bindings = PyTuple_GET_ITEM(value, 2);
        if (!generation || !PyTuple_CheckExact(aliases) || !PyTuple_CheckExact(bindings))
            return {};
        Manifest result{*generation, {}, {}};
        result.aliases.reserve(PyTuple_GET_SIZE(aliases));
        result.bindings.reserve(PyTuple_GET_SIZE(bindings));
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(aliases); ++i) {
            auto* entry = PyTuple_GET_ITEM(aliases, i);
            if (!execution_py_detail::tuple(entry, 5))
                return {};
            auto alias = converter<std::string>::from(ctx, PyTuple_GET_ITEM(entry, 0));
            auto canonical = converter<std::string>::from(ctx, PyTuple_GET_ITEM(entry, 1));
            auto mode = history_py_detail::integer(PyTuple_GET_ITEM(entry, 2));
            auto* visible = PyTuple_GET_ITEM(entry, 3);
            auto token = history_py_detail::integer(PyTuple_GET_ITEM(entry, 4));
            if (!alias || !canonical || !mode || *mode > 2 || !PyBool_Check(visible) || !token)
                return {};
            result.aliases.push_back({std::move(*alias), std::move(*canonical),
                                      static_cast<Mode>(*mode), visible == Py_True, *token});
        }
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(bindings); ++i) {
            auto* entry = PyTuple_GET_ITEM(bindings, i);
            if (!execution_py_detail::tuple(entry, 3))
                return {};
            auto canonical = converter<std::string>::from(ctx, PyTuple_GET_ITEM(entry, 0));
            auto target = converter<std::string>::from(ctx, PyTuple_GET_ITEM(entry, 1));
            auto token = history_py_detail::integer(PyTuple_GET_ITEM(entry, 2));
            if (!canonical || !target || !token)
                return {};
            result.bindings.push_back({std::move(*canonical), std::move(*target), *token});
        }
        return optional<Manifest>(std::move(result));
    }
};
template <> struct py_backend::converter<::pal::native_v1::execution::BuildReceipt> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::execution::BuildReceipt const& r) {
        return history_py_detail::checked(
            Py_BuildValue("(iNK)", static_cast<int>(r.outcome.code),
                          execution_py_detail::diagnostic(ctx, r.outcome),
                          static_cast<unsigned long long>(r.generation)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::execution::RouteReceipt> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::execution::RouteReceipt const& r) {
        return history_py_detail::checked(
            Py_BuildValue("(iNKi)", static_cast<int>(r.outcome.code),
                          execution_py_detail::diagnostic(ctx, r.outcome),
                          static_cast<unsigned long long>(r.token), static_cast<int>(r.mode)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::execution::ModelRouteReceipt> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::execution::ModelRouteReceipt const& r) {
        return history_py_detail::checked(
            Py_BuildValue("(iNKii)", static_cast<int>(r.route.outcome.code),
                          execution_py_detail::diagnostic(ctx, r.route.outcome),
                          static_cast<unsigned long long>(r.route.token),
                          static_cast<int>(r.route.mode), static_cast<int>(r.intent)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::execution::BindingReceipt> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::execution::BindingReceipt const& r) {
        return history_py_detail::checked(
            Py_BuildValue("(iNK)", static_cast<int>(r.outcome.code),
                          execution_py_detail::diagnostic(ctx, r.outcome),
                          static_cast<unsigned long long>(r.token)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::execution::CanonicalReceipt> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::execution::CanonicalReceipt const& r) {
        py_backend::object_ref outcome(execution_py_detail::diagnostic(ctx, r.outcome),
                                       py_backend::ref_policy::owned);
        py_backend::object_ref canonical(converter<std::string>::to(ctx, r.canonical),
                                         py_backend::ref_policy::owned);
        return history_py_detail::checked(Py_BuildValue("(iNN)", static_cast<int>(r.outcome.code),
                                                        outcome.release(), canonical.release()));
    }
};
template <> struct py_backend::converter<::pal::native_v1::execution::TargetsReceipt> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::execution::TargetsReceipt const& r) {
        py_backend::object_ref outcome(execution_py_detail::diagnostic(ctx, r.outcome),
                                       py_backend::ref_policy::owned);
        py_backend::object_ref targets(history_py_detail::checked(PyTuple_New(r.targets.size())),
                                       py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < r.targets.size(); ++i)
            PyTuple_SET_ITEM(targets.get(), i, converter<std::string>::to(ctx, r.targets[i]));
        return history_py_detail::checked(Py_BuildValue("(iNN)", static_cast<int>(r.outcome.code),
                                                        outcome.release(), targets.release()));
    }
};
}
