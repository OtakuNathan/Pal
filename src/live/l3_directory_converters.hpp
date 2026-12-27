#pragma once
namespace portal {
template <> struct py_backend::converter<::pal::native_v1::memory::ProviderSelection> {
    using Value = ::pal::native_v1::memory::ProviderSelection;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 2))
            return {};
        auto id = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 0));
        auto* flag = PyTuple_GET_ITEM(raw, 1);
        if (!id || !PyBool_Check(flag))
            return {};
        return Value{std::move(*id), flag == Py_True};
    }
};
template <> struct py_backend::converter<::pal::native_v1::memory::ProviderSelectionReceipt> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::memory::ProviderSelectionReceipt value) {
        return history_py_detail::checked(
            Py_BuildValue("(iN)", static_cast<int>(value.code),
                          converter<std::string>::to(ctx, std::move(value.id))));
    }
};
template <> struct py_backend::converter<::pal::native_v1::memory::CommittedGenerationFacts> {
    using Value = ::pal::native_v1::memory::CommittedGenerationFacts;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 4))
            return {};
        auto provider = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 0));
        auto generation = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 1));
        auto selected = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 2));
        auto committed = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 3));
        if (!provider || !generation || !selected || !committed)
            return {};
        return Value{std::move(*provider), std::move(*generation), std::move(*selected),
                     std::move(*committed)};
    }
};
template <> struct py_backend::converter<::pal::native_v1::memory::BoundGenerationFacts> {
    using Value = ::pal::native_v1::memory::BoundGenerationFacts;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 4))
            return {};
        auto provider = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 0));
        auto generation = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 1));
        auto repository = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 2));
        auto* ready = PyTuple_GET_ITEM(raw, 3);
        if (!provider || !generation || !repository || !PyBool_Check(ready))
            return {};
        return Value{std::move(*provider), std::move(*generation), std::move(*repository),
                     ready == Py_True};
    }
};
template <> struct py_backend::converter<::pal::native_v1::memory::GenerationDecision> {
    static PyObject* to(context_t&, ::pal::native_v1::memory::GenerationDecision value) {
        return history_py_detail::checked(
            Py_BuildValue("(iO)", static_cast<int>(value.code), value.ready ? Py_True : Py_False));
    }
};
template <> struct py_backend::converter<::pal::native_v1::memory::CatalogPath> {
    using Value = ::pal::native_v1::memory::CatalogPath;
    static optional<Value> from(context_t&, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 2))
            return {};
        auto* bytes = PyTuple_GET_ITEM(raw, 0);
        auto* flag = PyTuple_GET_ITEM(raw, 1);
        if (!PyBytes_CheckExact(bytes) || !PyBool_Check(flag))
            return {};
        return Value{std::string(PyBytes_AS_STRING(bytes),
                                 static_cast<std::size_t>(PyBytes_GET_SIZE(bytes))),
                     flag == Py_True};
    }
};
template <> struct py_backend::converter<::pal::native_v1::memory::CatalogReceipt> {
    static PyObject* to(context_t&, ::pal::native_v1::memory::CatalogReceipt value) {
        return history_py_detail::checked(PyLong_FromLong(static_cast<int>(value.code)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::memory::BindingBegin> {
    using Value = ::pal::native_v1::memory::BindingBegin;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 7))
            return {};
        auto provider = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 0));
        auto generation = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 1));
        auto selected = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 2));
        auto committed = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 3));
        auto mount = history_py_detail::integer(PyTuple_GET_ITEM(raw, 4)),
             payload = history_py_detail::integer(PyTuple_GET_ITEM(raw, 5));
        auto* path = PyTuple_GET_ITEM(raw, 6);
        if (!provider || !generation || !selected || !committed || !mount || !payload ||
            !PyBytes_CheckExact(path))
            return {};
        return Value{
            {std::move(*provider), std::move(*generation), std::move(*selected),
             std::move(*committed)},
            *mount,
            *payload,
            std::string(PyBytes_AS_STRING(path), static_cast<std::size_t>(PyBytes_GET_SIZE(path)))};
    }
};
template <> struct py_backend::converter<::pal::native_v1::memory::BindingReceipt> {
    using Value = ::pal::native_v1::memory::BindingReceipt;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 6))
            return {};
        auto code = history_py_detail::integer(PyTuple_GET_ITEM(raw, 0)),
             op = history_py_detail::integer(PyTuple_GET_ITEM(raw, 1)),
             mount = history_py_detail::integer(PyTuple_GET_ITEM(raw, 2)),
             payload = history_py_detail::integer(PyTuple_GET_ITEM(raw, 3));
        auto provider = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 4));
        auto generation = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 5));
        if (!code || *code > 8 || !op || !mount || !payload || !provider || !generation)
            return {};
        return Value{static_cast<::pal::native_v1::memory::BindingCode>(*code),
                     *op,
                     *mount,
                     *payload,
                     std::move(*provider),
                     std::move(*generation)};
    }
    static PyObject* to(context_t& ctx, Value value) {
        return history_py_detail::checked(
            Py_BuildValue("(iKKKNN)", static_cast<int>(value.code),
                          static_cast<unsigned long long>(value.operation),
                          static_cast<unsigned long long>(value.mount),
                          static_cast<unsigned long long>(value.payload),
                          converter<std::string>::to(ctx, std::move(value.provider)),
                          converter<std::string>::to(ctx, std::move(value.generation))));
    }
};
template <> struct py_backend::converter<::pal::native_v1::memory::BindingSettlement> {
    using Value = ::pal::native_v1::memory::BindingSettlement;
    using Identity = ::pal::native_v1::memory::BindingReceipt;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 7))
            return {};
        auto identity = converter<Identity>::from(ctx, PyTuple_GET_ITEM(raw, 0));
        auto* success = PyTuple_GET_ITEM(raw, 1);
        auto provider = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 2));
        auto generation = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 3));
        auto repository = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 4));
        auto* path = PyTuple_GET_ITEM(raw, 5);
        auto* ready = PyTuple_GET_ITEM(raw, 6);
        if (!identity || !PyBool_Check(success) || !provider || !generation || !repository ||
            !PyBytes_CheckExact(path) || !PyBool_Check(ready))
            return {};
        return Value{
            std::move(*identity),
            success == Py_True,
            std::move(*provider),
            std::move(*generation),
            std::move(*repository),
            std::string(PyBytes_AS_STRING(path), static_cast<std::size_t>(PyBytes_GET_SIZE(path))),
            ready == Py_True};
    }
};
}
