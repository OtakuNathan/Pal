#pragma once
namespace portal {
namespace channel_data = ::pal::native_v1::channel::endpoint_data;
template <> struct py_backend::converter<channel_data::Command> {
    static optional<channel_data::Command> from(context_t& ctx, PyObject* raw) {
        using namespace channel_data;
        if (!PyTuple_CheckExact(raw) || PyTuple_GET_SIZE(raw) < 2)
            return {};
        auto op = history_py_detail::integer(PyTuple_GET_ITEM(raw, 0));
        if (!op || *op > 6)
            return {};
        constexpr int sizes[]{2, 3, 3, 5, 4, 4, 4};
        if (PyTuple_GET_SIZE(raw) != sizes[*op])
            return {};
        auto field = [&](int i) { return catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, i)); };
        if (*op == 1) {
            std::optional<std::string> kind;
            if (PyTuple_GET_ITEM(raw, 1) != Py_None) {
                auto value = field(1);
                if (!value)
                    return {};
                kind = std::move(*value);
            }
            if (!PyBool_Check(PyTuple_GET_ITEM(raw, 2)))
                return {};
            return Command{List{std::move(kind), PyTuple_GET_ITEM(raw, 2) == Py_True}};
        }
        auto id = field(1);
        if (!id)
            return {};
        if (*op == 0)
            return Command{Get{std::move(*id)}};
        auto stamp = field(2);
        if (!stamp)
            return {};
        if (*op == 2)
            return Command{Find{std::move(*id), std::move(*stamp)}};
        if (*op == 4) {
            if (!PyBool_Check(PyTuple_GET_ITEM(raw, 3)))
                return {};
            return Command{
                Enabled{std::move(*id), std::move(*stamp), PyTuple_GET_ITEM(raw, 3) == Py_True}};
        }
        if (*op == 5) {
            std::optional<std::string> detached;
            if (PyTuple_GET_ITEM(raw, 3) != Py_None) {
                auto value = field(3);
                if (!value)
                    return {};
                detached = std::move(*value);
            }
            return Command{Attached{std::move(*id), std::move(*stamp), std::move(detached)}};
        }
        if (*op == 6) {
            auto value = field(3);
            if (!value)
                return {};
            return Command{Merge{std::move(*id), std::move(*stamp), std::move(*value)}};
        }
        auto mask = history_py_detail::integer(PyTuple_GET_ITEM(raw, 3));
        auto* values = PyTuple_GET_ITEM(raw, 4);
        if (!mask || *mask > 8191 || !catalog_py_detail::tuple(values, 13))
            return {};
        Patch patch{std::move(*id), std::move(*stamp)};
        auto present = [&](int i) { return (*mask & (1u << i)) != 0; };
        for (int i = 0; i < 13; ++i)
            if (!present(i) && PyTuple_GET_ITEM(values, i) != Py_None)
                return {};
        auto string = [&](int i, std::optional<std::string>& out) {
            if (!present(i))
                return true;
            auto converted = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(values, i));
            if (!converted)
                return false;
            out = std::move(*converted);
            return true;
        };
        auto boolean = [&](int i, std::optional<bool>& out) {
            if (!present(i))
                return true;
            auto* value = PyTuple_GET_ITEM(values, i);
            if (!PyBool_Check(value))
                return false;
            out = value == Py_True;
            return true;
        };
        auto nullable = [&](int i, std::optional<std::optional<std::string>>& out) {
            if (!present(i))
                return true;
            if (PyTuple_GET_ITEM(values, i) == Py_None) {
                out.emplace();
                return true;
            }
            std::optional<std::string> value;
            if (!string(i, value))
                return false;
            out.emplace(std::move(value));
            return true;
        };
        if (present(3)) {
            auto* value = PyTuple_GET_ITEM(values, 3);
            if (value == Py_None)
                patch.max_chars.emplace();
            else {
                if (!PyLong_CheckExact(value))
                    return {};
                auto number = PyLong_AsLongLong(value);
                if (PyErr_Occurred()) {
                    PyErr_Clear();
                    return {};
                }
                patch.max_chars.emplace(number);
            }
        }
        if (!string(0, patch.kind) || !string(1, patch.binding) || !boolean(2, patch.enabled) ||
            !nullable(4, patch.parse_mode) || !boolean(5, patch.segment) ||
            !boolean(6, patch.preserve) || !boolean(7, patch.typing) ||
            !boolean(8, patch.receipt) || !boolean(9, patch.edit) || !string(10, patch.metadata) ||
            !string(11, patch.policy) || !nullable(12, patch.detached))
            return {};
        return Command{std::move(patch)};
    }
};
template <> struct py_backend::converter<channel_data::Status> {
    static PyObject* to(context_t&, channel_data::Status value) {
        return history_py_detail::checked(Py_BuildValue("(iiii)", static_cast<int>(value.code),
                                                        value.system, value.cleanup,
                                                        static_cast<int>(value.extent)));
    }
};
template <> struct py_backend::converter<channel_data::Reply> {
    static PyObject* to(context_t& ctx, channel_data::Reply value) {
        auto text = [&](std::string item) {
            return converter<std::string>::to(ctx, std::move(item));
        };
        auto nullable = [&](std::optional<std::string> item) {
            return item ? text(std::move(*item)) : Py_NewRef(Py_None);
        };
        auto boolean = [](bool flag) { return flag ? Py_True : Py_False; };
        py_backend::object_ref rows(history_py_detail::checked(PyTuple_New(value.rows.size())),
                                    py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < value.rows.size(); ++i) {
            auto row = std::move(value.rows[i]);
            PyTuple_SET_ITEM(
                rows.get(), i,
                history_py_detail::checked(Py_BuildValue(
                    "(NNNONNOOOOONNNNN)", text(std::move(row.id)), text(std::move(row.kind)),
                    text(std::move(row.binding)), boolean(row.enabled),
                    row.max_chars ? PyLong_FromLongLong(*row.max_chars) : Py_NewRef(Py_None),
                    nullable(std::move(row.parse_mode)), boolean(row.segment),
                    boolean(row.preserve), boolean(row.typing), boolean(row.receipt),
                    boolean(row.edit), text(std::move(row.metadata)), text(std::move(row.policy)),
                    text(std::move(row.created)), text(std::move(row.updated)),
                    nullable(std::move(row.detached)))));
        }
        return history_py_detail::checked(Py_BuildValue(
            "(NN)", converter<channel_data::Status>::to(ctx, value.status), rows.release()));
    }
};
}
