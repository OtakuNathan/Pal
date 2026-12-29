#pragma once
namespace portal {
namespace review_coordinator = ::pal::native_v1::memory::review_coordinator;
template <> struct py_backend::converter<review_coordinator::Command> {
    static optional<review_coordinator::Command> from(context_t& ctx, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 10))
            return {};
        auto kind = history_py_detail::integer(PyTuple_GET_ITEM(raw, 0));
        if (!kind || *kind > 3 || !PyBool_Check(PyTuple_GET_ITEM(raw, 8)))
            return {};
        std::array<std::string, 7> fields;
        for (std::size_t i = 0; i < fields.size(); ++i) {
            auto value = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, i + 1));
            if (!value)
                return {};
            fields[i] = std::move(*value);
        }
        auto action = converter<::pal::native_v1::memory::review_state::Action>::from(
            ctx, PyTuple_GET_ITEM(raw, 9));
        if (!action)
            return {};
        return review_coordinator::Command{static_cast<review_coordinator::Kind>(*kind),
                                           std::move(fields[0]),
                                           std::move(fields[1]),
                                           std::move(fields[2]),
                                           std::move(fields[3]),
                                           std::move(fields[4]),
                                           std::move(fields[5]),
                                           std::move(fields[6]),
                                           PyTuple_GET_ITEM(raw, 8) == Py_True,
                                           std::move(*action)};
    }
};
template <> struct py_backend::converter<review_coordinator::FacetRequest> {
    static PyObject* to(context_t& ctx, review_coordinator::FacetRequest value) {
        auto text = [&](std::string field) {
            return converter<std::string>::to(ctx, std::move(field));
        };
        return history_py_detail::checked(Py_BuildValue(
            "(iNNNNN)", static_cast<int>(value.kind), text(std::move(value.provider)),
            text(std::move(value.batch)), text(std::move(value.source)),
            text(std::move(value.requests)), catalog_py_detail::strings_to(ctx, value.refs)));
    }
};
template <> struct py_backend::converter<review_coordinator::FacetReply> {
    static optional<review_coordinator::FacetReply> from(context_t& ctx, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 6))
            return {};
        auto code = history_py_detail::integer(PyTuple_GET_ITEM(raw, 0));
        if (!code || *code > 3)
            return {};
        std::array<std::string, 5> fields;
        for (std::size_t i = 0; i < fields.size(); ++i) {
            auto value = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, i + 1));
            if (!value)
                return {};
            fields[i] = std::move(*value);
        }
        return review_coordinator::FacetReply{static_cast<review_coordinator::FacetCode>(*code),
                                              std::move(fields[0]),
                                              std::move(fields[1]),
                                              std::move(fields[2]),
                                              std::move(fields[3]),
                                              std::move(fields[4])};
    }
};
template <> struct py_backend::converter<review_coordinator::Receipt> {
    static PyObject* to(context_t& ctx, review_coordinator::Receipt value) {
        return history_py_detail::checked(Py_BuildValue(
            "(NNNN)",
            converter<::pal::native_v1::memory::review_state::Reply>::to(ctx,
                                                                         std::move(value.domain)),
            converter<::pal::native_v1::memory::review::Status>::to(ctx, value.storage),
            converter<::pal::native_v1::memory::review::Status>::to(ctx, value.cleanup),
            converter<std::string>::to(ctx, std::move(value.result))));
    }
};
}
