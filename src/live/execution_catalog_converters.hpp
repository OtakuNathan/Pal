#pragma once
namespace portal {
namespace catalog_py_detail {
using namespace ::pal::native_v1::execution;
inline bool tuple(PyObject* value, Py_ssize_t size) noexcept {
    return PyTuple_CheckExact(value) && PyTuple_GET_SIZE(value) == size;
}
inline optional<std::string> text(py_backend::context_t& ctx, PyObject* value) {
    if (!PyUnicode_CheckExact(value))
        return {};
    return py_backend::converter<std::string>::from(ctx, value);
}
inline optional<std::vector<std::string>> strings(py_backend::context_t& ctx, PyObject* value) {
    if (!PyTuple_CheckExact(value))
        return {};
    std::vector<std::string> result;
    result.reserve(PyTuple_GET_SIZE(value));
    for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(value); ++i) {
        auto s = text(ctx, PyTuple_GET_ITEM(value, i));
        if (!s)
            return {};
        result.push_back(std::move(*s));
    }
    return optional<std::vector<std::string>>(std::move(result));
}
inline PyObject* strings_to(py_backend::context_t& ctx, std::vector<std::string> const& value) {
    py_backend::object_ref result(history_py_detail::checked(PyTuple_New(value.size())),
                                  py_backend::ref_policy::owned);
    for (std::size_t i = 0; i < value.size(); ++i)
        PyTuple_SET_ITEM(
            result.get(), i,
            history_py_detail::checked(py_backend::converter<std::string>::to(ctx, value[i])));
    return result.release();
}
}
template <> struct py_backend::converter<::pal::native_v1::execution::CatalogManifest> {
    static optional<::pal::native_v1::execution::CatalogManifest> from(context_t& ctx,
                                                                       PyObject* value) {
        using namespace ::pal::native_v1::execution;
        using namespace catalog_py_detail;
        if (!tuple(value, 3) && !tuple(value, 4))
            return {};
        auto generation = history_py_detail::integer(PyTuple_GET_ITEM(value, 0));
        auto* rows = PyTuple_GET_ITEM(value, 1);
        auto domains = text(ctx, PyTuple_GET_ITEM(value, 2));
        if (!generation || !PyTuple_CheckExact(rows) || !domains)
            return {};
        CatalogManifest result{*generation, {}, std::move(*domains)};
        result.rows.reserve(PyTuple_GET_SIZE(rows));
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(rows); ++i) {
            auto* entry = PyTuple_GET_ITEM(rows, i);
            if (!tuple(entry, 10))
                return {};
            std::array<std::string, 9> fields;
            for (unsigned j = 0; j < fields.size(); ++j) {
                auto s = text(ctx, PyTuple_GET_ITEM(entry, j < 6 ? j : j + 1));
                if (!s)
                    return {};
                fields[j] = std::move(*s);
            }
            auto tags = strings(ctx, PyTuple_GET_ITEM(entry, 6));
            if (!tags)
                return {};
            result.rows.push_back({std::move(fields[0]), std::move(fields[1]), std::move(fields[2]),
                                   std::move(fields[3]), std::move(fields[4]), std::move(fields[5]),
                                   std::move(*tags), std::move(fields[6]), std::move(fields[7]),
                                   std::move(fields[8])});
        }
        if (tuple(value, 4)) {
            auto* presentation = PyTuple_GET_ITEM(value, 3);
            if (!tuple(presentation, 2))
                return {};
            auto* domain_rows = PyTuple_GET_ITEM(presentation, 0);
            auto* alias_rows = PyTuple_GET_ITEM(presentation, 1);
            if (!PyTuple_CheckExact(domain_rows) || !PyTuple_CheckExact(alias_rows))
                return {};
            CatalogPresentationManifest compiled;
            compiled.domains.reserve(PyTuple_GET_SIZE(domain_rows));
            compiled.aliases.reserve(PyTuple_GET_SIZE(alias_rows));
            for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(domain_rows); ++i) {
                auto* entry = PyTuple_GET_ITEM(domain_rows, i);
                if (!tuple(entry, 4))
                    return {};
                auto domain = text(ctx, PyTuple_GET_ITEM(entry, 0));
                auto aliases = strings(ctx, PyTuple_GET_ITEM(entry, 1));
                auto description = text(ctx, PyTuple_GET_ITEM(entry, 2));
                auto count = history_py_detail::integer(PyTuple_GET_ITEM(entry, 3));
                if (!domain || !aliases || !description || !count)
                    return {};
                compiled.domains.push_back(
                    {std::move(*domain), std::move(*aliases), std::move(*description), *count});
            }
            for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(alias_rows); ++i) {
                auto* entry = PyTuple_GET_ITEM(alias_rows, i);
                if (!tuple(entry, 2))
                    return {};
                auto alias = text(ctx, PyTuple_GET_ITEM(entry, 0));
                auto canonical = text(ctx, PyTuple_GET_ITEM(entry, 1));
                if (!alias || !canonical)
                    return {};
                compiled.aliases.push_back({std::move(*alias), std::move(*canonical)});
            }
            result.presentation.emplace(std::move(compiled));
        }
        return optional<CatalogManifest>(std::move(result));
    }
};
template <> struct py_backend::converter<::pal::native_v1::execution::CatalogText> {
    static optional<::pal::native_v1::execution::CatalogText> from(context_t&, PyObject* value) {
        using ::pal::native_v1::execution::CatalogText;
        if (!PyUnicode_CheckExact(value))
            return {};
        Py_ssize_t size = 0;
        auto* data = PyUnicode_AsUTF8AndSize(value, &size);
        if (data)
            return CatalogText{std::string(data, static_cast<std::size_t>(size))};
        // Preserve authored Python surrogate strings exactly. Normal UTF-8 uses
        // the interpreter's cached bytes; only this explicit input spelling
        // compatibility path allocates the temporary encoded bytes.
        if (!PyErr_ExceptionMatches(PyExc_UnicodeEncodeError))
            return {};
        PyErr_Clear();
        py_backend::object_ref bytes(
            history_py_detail::checked(PyUnicode_AsEncodedString(value, "utf-8", "surrogatepass")),
            py_backend::ref_policy::owned);
        return CatalogText{std::string(PyBytes_AS_STRING(bytes.get()),
                                       static_cast<std::size_t>(PyBytes_GET_SIZE(bytes.get())))};
    }
};
template <> struct py_backend::converter<::pal::native_v1::execution::CatalogDomainBatch> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::execution::CatalogDomainBatch value) {
        py_backend::object_ref rows(history_py_detail::checked(PyTuple_New(value.rows.size())),
                                    py_backend::ref_policy::owned);
        std::size_t i = 0;
        for (auto& row : value.rows)
            PyTuple_SET_ITEM(rows.get(), i++,
                             history_py_detail::checked(Py_BuildValue(
                                 "(NNNN)", converter<std::string>::to(ctx, std::move(row.domain)),
                                 catalog_py_detail::strings_to(ctx, row.aliases),
                                 converter<std::string>::to(ctx, std::move(row.description)),
                                 PyLong_FromUnsignedLongLong(row.tool_count))));
        return history_py_detail::checked(
            Py_BuildValue("(iN)", static_cast<int>(value.code), rows.release()));
    }
};
template <> struct py_backend::converter<::pal::native_v1::execution::CatalogTextProjection> {
    static PyObject* to(context_t&, ::pal::native_v1::execution::CatalogTextProjection value) {
        return history_py_detail::checked(
            Py_BuildValue("(iN)", static_cast<int>(value.code),
                          history_py_detail::checked(PyUnicode_DecodeUTF8(
                              value.value.data(), value.value.size(), "surrogatepass"))));
    }
};
template <> struct py_backend::converter<::pal::native_v1::execution::CatalogProjectedText> {
    static PyObject* to(context_t&, ::pal::native_v1::execution::CatalogProjectedText value) {
        auto* replacement =
            value.replacement
                ? history_py_detail::checked(PyUnicode_DecodeUTF8(
                      value.replacement->data(), value.replacement->size(), "surrogatepass"))
                : Py_NewRef(Py_None);
        return history_py_detail::checked(
            Py_BuildValue("(iN)", static_cast<int>(value.code), replacement));
    }
};
template <> struct py_backend::converter<::pal::native_v1::execution::CatalogQuery> {
    static optional<::pal::native_v1::execution::CatalogQuery> from(context_t& ctx,
                                                                    PyObject* value) {
        using namespace ::pal::native_v1::execution;
        using namespace catalog_py_detail;
        if (!tuple(value, 6))
            return {};
        std::array<std::string, 5> fields;
        for (unsigned j = 0; j < fields.size(); ++j) {
            auto s = text(ctx, PyTuple_GET_ITEM(value, j));
            if (!s)
                return {};
            fields[j] = std::move(*s);
        }
        auto tags = strings(ctx, PyTuple_GET_ITEM(value, 5));
        if (!tags)
            return {};
        return optional<CatalogQuery>({std::move(fields[0]), std::move(fields[1]),
                                       std::move(fields[2]), std::move(fields[3]),
                                       std::move(fields[4]), std::move(*tags)});
    }
};
template <> struct py_backend::converter<::pal::native_v1::execution::CatalogBuild> {
    static PyObject* to(context_t&, ::pal::native_v1::execution::CatalogBuild const& r) {
        return history_py_detail::checked(Py_BuildValue(
            "(iK)", static_cast<int>(r.code), static_cast<unsigned long long>(r.generation)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::execution::CatalogSelection> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::execution::CatalogSelection const& r) {
        py_backend::object_ref selected(catalog_py_detail::strings_to(ctx, r.selected),
                                        py_backend::ref_policy::owned);
        py_backend::object_ref domains(catalog_py_detail::strings_to(ctx, r.domains),
                                       py_backend::ref_policy::owned);
        py_backend::object_ref exact(
            history_py_detail::checked(converter<std::string>::to(ctx, r.exact_alias)),
            py_backend::ref_policy::owned);
        return history_py_detail::checked(Py_BuildValue("(iNNN)", static_cast<int>(r.code),
                                                        selected.release(), domains.release(),
                                                        exact.release()));
    }
};
template <> struct py_backend::converter<::pal::native_v1::execution::CatalogPayload> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::execution::CatalogPayload const& r) {
        return history_py_detail::checked(
            Py_BuildValue("(iN)", static_cast<int>(r.code),
                          history_py_detail::checked(converter<std::string>::to(ctx, r.value))));
    }
};
template <> struct py_backend::converter<::pal::native_v1::execution::CatalogBatch> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::execution::CatalogBatch const& r) {
        return history_py_detail::checked(Py_BuildValue(
            "(iN)", static_cast<int>(r.code), catalog_py_detail::strings_to(ctx, r.values)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::execution::SurfaceManifest> {
    static optional<::pal::native_v1::execution::SurfaceManifest> from(context_t& ctx,
                                                                       PyObject* value) {
        using namespace ::pal::native_v1::execution;
        using namespace catalog_py_detail;
        if (!PyTuple_CheckExact(value))
            return {};
        SurfaceManifest result;
        result.rows.reserve(PyTuple_GET_SIZE(value));
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(value); ++i) {
            auto* entry = PyTuple_GET_ITEM(value, i);
            if (!tuple(entry, 3))
                return {};
            auto alias = text(ctx, PyTuple_GET_ITEM(entry, 0));
            auto signature = text(ctx, PyTuple_GET_ITEM(entry, 1));
            auto provider = text(ctx, PyTuple_GET_ITEM(entry, 2));
            if (!alias || !signature || !provider)
                return {};
            result.rows.push_back({std::move(*alias), std::move(*signature), std::move(*provider)});
        }
        return optional<SurfaceManifest>(std::move(result));
    }
};
template <> struct py_backend::converter<::pal::native_v1::execution::SurfaceReceipt> {
    static PyObject* to(context_t& ctx,
                        ::pal::native_v1::execution::SurfaceReceipt const& receipt) {
        return history_py_detail::checked(Py_BuildValue(
            "(iN)", static_cast<int>(receipt.code),
            history_py_detail::checked(converter<std::string>::to(ctx, receipt.alias))));
    }
};

}
