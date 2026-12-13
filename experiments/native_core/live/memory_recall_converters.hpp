#pragma once
namespace portal {
namespace memory_recall = ::pal::native_v1::memory::recall;
template <> struct py_backend::converter<memory_recall::Input> {
    static optional<memory_recall::Input> from(context_t& ctx, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 10))
            return {};
        std::array<std::string, 6> fields;
        for (std::size_t i = 0; i < fields.size(); ++i) {
            auto item = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, i));
            if (!item)
                return {};
            fields[i] = std::move(*item);
        }
        auto queries = catalog_py_detail::strings(ctx, PyTuple_GET_ITEM(raw, 6));
        auto topics = catalog_py_detail::strings(ctx, PyTuple_GET_ITEM(raw, 7));
        std::optional<std::string> kind;
        auto kind_raw = PyTuple_GET_ITEM(raw, 8);
        if (kind_raw != Py_None) {
            auto value = catalog_py_detail::text(ctx, kind_raw);
            if (!value)
                return {};
            kind = std::move(*value);
        }
        auto limit = PyTuple_GET_ITEM(raw, 9);
        if (!queries || !topics || !PyLong_CheckExact(limit))
            return {};
        auto number = PyLong_AsLong(limit);
        if (PyErr_Occurred() || number < 0 || number > 10) {
            PyErr_Clear();
            return {};
        }
        return memory_recall::Input{std::move(fields[0]), std::move(fields[1]),
                                    std::move(fields[2]), std::move(fields[3]),
                                    std::move(fields[4]), std::move(fields[5]),
                                    std::move(*queries),  std::move(*topics),
                                    std::move(kind),      static_cast<int>(number)};
    }
};
template <> struct py_backend::converter<memory_recall::Query> {
    static PyObject* to(context_t& ctx, memory_recall::Query value) {
        auto text = [&](std::string field) {
            return converter<std::string>::to(ctx, std::move(field));
        };
        return history_py_detail::checked(Py_BuildValue(
            "(NNNNNNNNNi)", text(std::move(value.provider)), text(std::move(value.mem_ref)),
            text(std::move(value.level)), text(std::move(value.task_id)),
            text(std::move(value.view)), text(std::move(value.scope)),
            catalog_py_detail::strings_to(ctx, value.queries),
            catalog_py_detail::strings_to(ctx, value.topic_scope),
            value.kind ? text(std::move(*value.kind)) : Py_NewRef(Py_None), value.limit));
    }
};
template <> struct py_backend::converter<memory_recall::FacetReply> {
    static optional<memory_recall::FacetReply> from(context_t& ctx, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 5) || !PyBool_Check(PyTuple_GET_ITEM(raw, 0)))
            return {};
        std::array<std::string, 4> fields;
        for (std::size_t i = 0; i < fields.size(); ++i) {
            auto item = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, i + 1));
            if (!item)
                return {};
            fields[i] = std::move(*item);
        }
        return memory_recall::FacetReply{PyTuple_GET_ITEM(raw, 0) == Py_True, std::move(fields[0]),
                                         std::move(fields[1]), std::move(fields[2]),
                                         std::move(fields[3])};
    }
};
template <> struct py_backend::converter<memory_recall::Receipt> {
    static PyObject* to(context_t& ctx, memory_recall::Receipt value) {
        auto text = [&](std::string field) {
            return converter<std::string>::to(ctx, std::move(field));
        };
        return history_py_detail::checked(
            Py_BuildValue("(iNNN)", static_cast<int>(value.code), text(std::move(value.structured)),
                          text(std::move(value.text)), text(std::move(value.diagnostic))));
    }
};
}
