#pragma once
namespace portal {
namespace catalog_py_detail {
using namespace ::pal::native_v1::execution;
inline bool tuple(PyObject* value, Py_ssize_t size) noexcept { return PyTuple_CheckExact(value) && PyTuple_GET_SIZE(value) == size; }
inline optional<std::string> text(py_backend::context_t& ctx, PyObject* value) {
  if(!PyUnicode_CheckExact(value)) return {};
  return py_backend::converter<std::string>::from(ctx, value);
}
inline optional<std::vector<std::string>> strings(py_backend::context_t& ctx, PyObject* value) {
  if(!PyTuple_CheckExact(value)) return {};
  std::vector<std::string> result;
  result.reserve(PyTuple_GET_SIZE(value));
  for(Py_ssize_t i = 0; i < PyTuple_GET_SIZE(value); ++i) {
    auto s = text(ctx, PyTuple_GET_ITEM(value, i));
    if(!s) return {};
    result.push_back(std::move(*s));
  }
  return optional<std::vector<std::string>>(std::move(result));
}
inline PyObject* strings_to(py_backend::context_t& ctx, std::vector<std::string> const& value) {
  py_backend::object_ref result(history_py_detail::checked(PyTuple_New(value.size())), py_backend::ref_policy::owned);
  for(std::size_t i = 0; i < value.size(); ++i)
    PyTuple_SET_ITEM(result.get(), i, history_py_detail::checked(py_backend::converter<std::string>::to(ctx, value[i])));
  return result.release();
}
}
template <> struct py_backend::converter<::pal::native_v1::execution::CatalogManifest> {
  static optional<::pal::native_v1::execution::CatalogManifest> from(context_t& ctx, PyObject* value) {
    using namespace ::pal::native_v1::execution;
    using namespace catalog_py_detail;
    if(!tuple(value, 3)) return {};
    auto generation = history_py_detail::integer(PyTuple_GET_ITEM(value, 0));
    auto* rows = PyTuple_GET_ITEM(value, 1);
    auto domains = text(ctx, PyTuple_GET_ITEM(value, 2));
    if(!generation || !PyTuple_CheckExact(rows) || !domains) return {};
    CatalogManifest result{*generation, {}, std::move(*domains)};
    result.rows.reserve(PyTuple_GET_SIZE(rows));
    for(Py_ssize_t i = 0; i < PyTuple_GET_SIZE(rows); ++i) {
      auto* entry = PyTuple_GET_ITEM(rows, i);
      if(!tuple(entry, 10)) return {};
      std::array<std::string, 9> fields;
      for(unsigned j = 0; j < fields.size(); ++j) {
        auto s = text(ctx, PyTuple_GET_ITEM(entry, j < 6 ? j : j + 1));
        if(!s) return {};
        fields[j] = std::move(*s);
      }
      auto tags = strings(ctx, PyTuple_GET_ITEM(entry, 6));
      if(!tags) return {};
      result.rows.push_back({std::move(fields[0]), std::move(fields[1]), std::move(fields[2]), std::move(fields[3]), std::move(fields[4]), std::move(fields[5]),
                             std::move(*tags), std::move(fields[6]), std::move(fields[7]), std::move(fields[8])});
    }
    return optional<CatalogManifest>(std::move(result));
  }
};
template <> struct py_backend::converter<::pal::native_v1::execution::CatalogQuery> {
  static optional<::pal::native_v1::execution::CatalogQuery> from(context_t& ctx, PyObject* value) {
    using namespace ::pal::native_v1::execution;
    using namespace catalog_py_detail;
    if(!tuple(value, 6)) return {};
    std::array<std::string, 5> fields;
    for(unsigned j = 0; j < fields.size(); ++j) {
      auto s = text(ctx, PyTuple_GET_ITEM(value, j));
      if(!s) return {};
      fields[j] = std::move(*s);
    }
    auto tags = strings(ctx, PyTuple_GET_ITEM(value, 5));
    if(!tags) return {};
    return optional<CatalogQuery>(
        {std::move(fields[0]), std::move(fields[1]), std::move(fields[2]), std::move(fields[3]), std::move(fields[4]), std::move(*tags)});
  }
};
template <> struct py_backend::converter<::pal::native_v1::execution::CatalogBuild> {
  static PyObject* to(context_t&, ::pal::native_v1::execution::CatalogBuild const& r) {
    return history_py_detail::checked(Py_BuildValue("(iK)", static_cast<int>(r.code), static_cast<unsigned long long>(r.generation)));
  }
};
template <> struct py_backend::converter<::pal::native_v1::execution::CatalogSelection> {
  static PyObject* to(context_t& ctx, ::pal::native_v1::execution::CatalogSelection const& r) {
    py_backend::object_ref selected(catalog_py_detail::strings_to(ctx, r.selected), py_backend::ref_policy::owned);
    py_backend::object_ref domains(catalog_py_detail::strings_to(ctx, r.domains), py_backend::ref_policy::owned);
    py_backend::object_ref exact(history_py_detail::checked(converter<std::string>::to(ctx, r.exact_alias)), py_backend::ref_policy::owned);
    return history_py_detail::checked(Py_BuildValue("(iNNN)", static_cast<int>(r.code), selected.release(), domains.release(), exact.release()));
  }
};
template <> struct py_backend::converter<::pal::native_v1::execution::CatalogPayload> {
  static PyObject* to(context_t& ctx, ::pal::native_v1::execution::CatalogPayload const& r) {
    return history_py_detail::checked(Py_BuildValue("(iN)", static_cast<int>(r.code), history_py_detail::checked(converter<std::string>::to(ctx, r.value))));
  }
};
template <> struct py_backend::converter<::pal::native_v1::execution::CatalogBatch> {
  static PyObject* to(context_t& ctx, ::pal::native_v1::execution::CatalogBatch const& r) {
    return history_py_detail::checked(Py_BuildValue("(iN)", static_cast<int>(r.code), catalog_py_detail::strings_to(ctx, r.values)));
  }
};
template <> struct py_backend::converter<::pal::native_v1::execution::SurfaceManifest> {
  static optional<::pal::native_v1::execution::SurfaceManifest> from(context_t& ctx, PyObject* value) {
    using namespace ::pal::native_v1::execution;
    using namespace catalog_py_detail;
    if(!PyTuple_CheckExact(value)) return {};
    SurfaceManifest result;
    result.rows.reserve(PyTuple_GET_SIZE(value));
    for(Py_ssize_t i = 0; i < PyTuple_GET_SIZE(value); ++i) {
      auto* entry = PyTuple_GET_ITEM(value, i);
      if(!tuple(entry, 3)) return {};
      auto alias = text(ctx, PyTuple_GET_ITEM(entry, 0));
      auto signature = text(ctx, PyTuple_GET_ITEM(entry, 1));
      auto provider = text(ctx, PyTuple_GET_ITEM(entry, 2));
      if(!alias || !signature || !provider) return {};
      result.rows.push_back({std::move(*alias), std::move(*signature), std::move(*provider)});
    }
    return optional<SurfaceManifest>(std::move(result));
  }
};
template <> struct py_backend::converter<::pal::native_v1::execution::SurfaceReceipt> {
  static PyObject* to(context_t& ctx, ::pal::native_v1::execution::SurfaceReceipt const& receipt) {
    return history_py_detail::checked(
        Py_BuildValue("(iN)", static_cast<int>(receipt.code), history_py_detail::checked(converter<std::string>::to(ctx, receipt.alias))));
  }
};

}
