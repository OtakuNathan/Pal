#pragma once
namespace portal {
namespace replay_catalogue_py = ::pal::native_v1::model::replay_catalogue;
template <> struct py_backend::converter<replay_catalogue_py::Input> {
    using Input = replay_catalogue_py::Input;
    static optional<Input> from(context_t& ctx, PyObject* raw) {
        using role_admission_py::text;
        if (!PyTuple_CheckExact(raw))
            return Input{false};
        Input result;
        result.rows.reserve(static_cast<std::size_t>(PyTuple_GET_SIZE(raw)));
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(raw); ++i) {
            auto* source = PyTuple_GET_ITEM(raw, i);
            if (!PyTuple_CheckExact(source) || PyTuple_GET_SIZE(source) != 12)
                return Input{false};
            std::array<std::string, 10> values;
            for (std::size_t j = 0; j < values.size(); ++j) {
                auto value = text(ctx, PyTuple_GET_ITEM(source, static_cast<Py_ssize_t>(j)));
                if (!value)
                    return Input{false};
                values[j] = std::move(*value);
            }
            replay_catalogue_py::Row row{std::move(values[0]), std::move(values[1]),
                                         std::move(values[2]), std::move(values[3]),
                                         std::move(values[4]), std::move(values[5]),
                                         std::move(values[6]), std::move(values[7]),
                                         std::move(values[8]), std::move(values[9])};
            auto* contract = PyTuple_GET_ITEM(source, 10);
            if (contract != Py_None) {
                auto text_value = text(ctx, contract);
                if (!text_value)
                    return Input{false};
                row.replay_contract = std::move(*text_value);
            }
            auto* aliases = PyTuple_GET_ITEM(source, 11);
            if (!PyTuple_CheckExact(aliases))
                return Input{false};
            for (Py_ssize_t j = 0; j < PyTuple_GET_SIZE(aliases); ++j) {
                auto* entry = PyTuple_GET_ITEM(aliases, j);
                if (!PyTuple_CheckExact(entry) || PyTuple_GET_SIZE(entry) != 2)
                    return Input{false};
                auto former = text(ctx, PyTuple_GET_ITEM(entry, 0));
                auto origin = text(ctx, PyTuple_GET_ITEM(entry, 1));
                if (!former || !origin)
                    return Input{false};
                row.aliases.emplace_back(std::move(*former), std::move(*origin));
            }
            result.rows.push_back(std::move(row));
        }
        return result;
    }
};
template <> struct py_backend::converter<replay_catalogue_py::Receipt> {
    using Receipt = replay_catalogue_py::Receipt;
    static PyObject* to(context_t& ctx, Receipt value) {
        py_backend::object_ref rows(history_py_detail::checked(PyTuple_New(
                                        static_cast<Py_ssize_t>(value.selections.size()))),
                                    py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < value.selections.size(); ++i) {
            auto& item = value.selections[i];
            py_backend::object_ref bindings(history_py_detail::checked(PyTuple_New(
                                                static_cast<Py_ssize_t>(item.bindings.size()))),
                                            py_backend::ref_policy::owned);
            for (std::size_t j = 0; j < item.bindings.size(); ++j) {
                auto& binding = item.bindings[j];
                PyTuple_SET_ITEM(
                    bindings.get(), j,
                    history_py_detail::checked(Py_BuildValue(
                        "(NNN)", converter<std::string>::to(ctx, std::move(binding.shape)),
                        converter<std::string>::to(ctx, std::move(binding.endpoint)),
                        converter<std::string>::to(ctx, std::move(binding.model)))));
            }
            py_backend::object_ref aliases(history_py_detail::checked(PyTuple_New(
                                               static_cast<Py_ssize_t>(item.aliases.size()))),
                                           py_backend::ref_policy::owned);
            std::size_t j = 0;
            for (auto const& alias : item.aliases)
                PyTuple_SET_ITEM(
                    aliases.get(), j++,
                    history_py_detail::checked(converter<std::string>::to(ctx, alias)));
            PyTuple_SET_ITEM(rows.get(), i,
                             history_py_detail::checked(Py_BuildValue(
                                 "(NNN)", converter<std::string>::to(ctx, std::move(item.endpoint)),
                                 bindings.release(), aliases.release())));
        }
        return history_py_detail::checked(
            Py_BuildValue("(iN)", static_cast<int>(value.code), rows.release()));
    }
};
}
