#pragma once
namespace portal {
namespace control_route_py {
inline optional<::pal::native_v1::control::RouteKind> kind(PyObject* value) {
    auto number = history_py_detail::integer(value);
    if (!number || *number > 2)
        return {};
    return static_cast<::pal::native_v1::control::RouteKind>(*number);
}
}
template <> struct py_backend::converter<::pal::native_v1::control::Contribution> {
    using Input = ::pal::native_v1::control::Contribution;
    static optional<Input> from(context_t& ctx, PyObject* value) {
        if (!catalog_py_detail::tuple(value, 2))
            return {};
        auto owner = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(value, 0));
        auto* rows = PyTuple_GET_ITEM(value, 1);
        if (!owner || !PyTuple_CheckExact(rows))
            return {};
        Input result{std::move(*owner), {}};
        result.routes.reserve(PyTuple_GET_SIZE(rows));
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(rows); ++i) {
            auto* row = PyTuple_GET_ITEM(rows, i);
            if (!catalog_py_detail::tuple(row, 3))
                return {};
            auto kind = control_route_py::kind(PyTuple_GET_ITEM(row, 0));
            auto key = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(row, 1));
            auto slot = history_py_detail::integer(PyTuple_GET_ITEM(row, 2));
            if (!kind || !key || !slot)
                return {};
            result.routes.push_back({*kind, std::move(*key), *slot});
        }
        return result;
    }
};
template <> struct py_backend::converter<::pal::native_v1::control::RouteQuery> {
    using Input = ::pal::native_v1::control::RouteQuery;
    static optional<Input> from(context_t& ctx, PyObject* value) {
        if (!catalog_py_detail::tuple(value, 2))
            return {};
        auto kind = control_route_py::kind(PyTuple_GET_ITEM(value, 0));
        auto key = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(value, 1));
        if (!kind || !key)
            return {};
        return Input{*kind, std::move(*key)};
    }
};
template <> struct py_backend::converter<::pal::native_v1::control::ExactRoute> {
    using Input = ::pal::native_v1::control::ExactRoute;
    static optional<Input> from(context_t& ctx, PyObject* value) {
        if (!catalog_py_detail::tuple(value, 4))
            return {};
        auto kind = control_route_py::kind(PyTuple_GET_ITEM(value, 0));
        auto key = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(value, 1));
        auto mount = history_py_detail::integer(PyTuple_GET_ITEM(value, 2));
        auto slot = history_py_detail::integer(PyTuple_GET_ITEM(value, 3));
        if (!kind || !key || !mount || !slot)
            return {};
        return Input{{*kind, std::move(*key)}, *mount, *slot};
    }
};
template <> struct py_backend::converter<::pal::native_v1::control::MountNumber> {
    static optional<::pal::native_v1::control::MountNumber> from(context_t&, PyObject* value) {
        auto number = history_py_detail::integer(value);
        if (!number)
            return {};
        return ::pal::native_v1::control::MountNumber{*number};
    }
};
template <> struct py_backend::converter<::pal::native_v1::control::Published> {
    static PyObject* to(context_t&, ::pal::native_v1::control::Published value) {
        return history_py_detail::checked(
            Py_BuildValue("(iKK)", static_cast<int>(value.code),
                          static_cast<unsigned long long>(value.generation),
                          static_cast<unsigned long long>(value.mount)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::control::RoutePin> {
    static PyObject* to(context_t&, ::pal::native_v1::control::RoutePin value) {
        return history_py_detail::checked(Py_BuildValue(
            "(iKK)", static_cast<int>(value.code), static_cast<unsigned long long>(value.mount),
            static_cast<unsigned long long>(value.slot)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::control::RegistryStatus> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::control::RegistryStatus value) {
        py_backend::object_ref rows(history_py_detail::checked(PyTuple_New(value.commands.size())),
                                    py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < value.commands.size(); ++i)
            PyTuple_SET_ITEM(rows.get(), i,
                             converter<std::string>::to(ctx, std::move(value.commands[i])));
        return history_py_detail::checked(
            Py_BuildValue("(iKKN)", static_cast<int>(value.code),
                          static_cast<unsigned long long>(value.generation),
                          static_cast<unsigned long long>(value.alias_count), rows.release()));
    }
};
template <> struct py_backend::converter<::pal::native_v1::control::CommandCatalogue> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::control::CommandCatalogue value) {
        py_backend::object_ref rows(history_py_detail::checked(PyTuple_New(value.rows.size())),
                                    py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < value.rows.size(); ++i) {
            auto& row = value.rows[i];
            py_backend::object_ref aliases(
                history_py_detail::checked(PyTuple_New(row.aliases.size())),
                py_backend::ref_policy::owned);
            for (std::size_t a = 0; a < row.aliases.size(); ++a)
                PyTuple_SET_ITEM(aliases.get(), a,
                                 history_py_detail::checked(
                                     converter<std::string>::to(ctx, std::move(row.aliases[a]))));
            PyTuple_SET_ITEM(rows.get(), i,
                             history_py_detail::checked(Py_BuildValue(
                                 "(NNKK)", converter<std::string>::to(ctx, std::move(row.name)),
                                 aliases.release(), static_cast<unsigned long long>(row.mount),
                                 static_cast<unsigned long long>(row.slot))));
        }
        return history_py_detail::checked(
            Py_BuildValue("(iKN)", static_cast<int>(value.code),
                          static_cast<unsigned long long>(value.generation), rows.release()));
    }
};
template <> struct py_backend::converter<::pal::native_v1::control::PanelRows> {
    using Input = ::pal::native_v1::control::PanelRows;
    static optional<Input> from(context_t& ctx, PyObject* value) {
        if (!PyTuple_CheckExact(value))
            return {};
        Input input;
        input.rows.reserve(PyTuple_GET_SIZE(value));
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(value); ++i) {
            auto* row = PyTuple_GET_ITEM(value, i);
            if (!catalog_py_detail::tuple(row, 3))
                return {};
            auto name = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(row, 0));
            auto usage = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(row, 1));
            auto description = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(row, 2));
            if (!name || !usage || !description)
                return {};
            input.rows.push_back({std::move(*name), std::move(*usage), std::move(*description)});
        }
        return input;
    }
};
template <> struct py_backend::converter<::pal::native_v1::control::PanelProjection> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::control::PanelProjection value) {
        py_backend::object_ref menu(history_py_detail::checked(PyTuple_New(value.menu.size())),
                                    py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < value.menu.size(); ++i) {
            auto& row = value.menu[i];
            PyTuple_SET_ITEM(menu.get(), i,
                             history_py_detail::checked(Py_BuildValue(
                                 "(NN)", converter<std::string>::to(ctx, std::move(row.name)),
                                 converter<std::string>::to(ctx, std::move(row.description)))));
        }
        return history_py_detail::checked(Py_BuildValue(
            "(NN)", converter<std::string>::to(ctx, std::move(value.text)), menu.release()));
    }
};
}
