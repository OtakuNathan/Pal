#pragma once
namespace portal {
template <> struct py_backend::converter<::pal::native_v1::persistence::manifest::HeaderQuery> {
  using Value = ::pal::native_v1::persistence::manifest::HeaderQuery;
  static optional<Value> from(context_t&, PyObject* raw) {
    if(!catalog_py_detail::tuple(raw, 2)) return {};
    auto* snapshot = PyTuple_GET_ITEM(raw, 0);
    auto* expected = PyTuple_GET_ITEM(raw, 1);
    if(!PyBytes_CheckExact(snapshot) || !PyBytes_CheckExact(expected)) return {};
    if(static_cast<std::uint64_t>(PyBytes_GET_SIZE(snapshot)) > ::pal::native_v1::persistence::max_record ||
       static_cast<std::uint64_t>(PyBytes_GET_SIZE(expected)) > ::pal::native_v1::persistence::max_record)
      return {};
    auto* first = reinterpret_cast<unsigned char const*>(PyBytes_AS_STRING(snapshot));
    auto* second = reinterpret_cast<unsigned char const*>(PyBytes_AS_STRING(expected));
    return Value{{first, first + PyBytes_GET_SIZE(snapshot)}, {second, second + PyBytes_GET_SIZE(expected)}};
  }
};
template <> struct py_backend::converter<::pal::native_v1::persistence::manifest::HeaderCode> {
  static PyObject* to(context_t&, ::pal::native_v1::persistence::manifest::HeaderCode value) { return PyLong_FromLong(static_cast<long>(value)); }
};
template <> struct py_backend::converter<::pal::native_v1::persistence::manifest::Query> {
  using Value = ::pal::native_v1::persistence::manifest::Query;
  static optional<Value> from(context_t& ctx, PyObject* raw) {
    using namespace ::pal::native_v1::persistence::manifest;
    using catalog_py_detail::text;
    using catalog_py_detail::tuple;
    if(!tuple(raw, 5)) return {};
    auto host = text(ctx, PyTuple_GET_ITEM(raw, 0));
    auto* current = PyTuple_GET_ITEM(raw, 1);
    auto mode = history_py_detail::integer(PyTuple_GET_ITEM(raw, 2));
    auto digest = text(ctx, PyTuple_GET_ITEM(raw, 3));
    auto* stored = PyTuple_GET_ITEM(raw, 4);
    if(!host || !mode || *mode > 2 || !digest || !PyTuple_CheckExact(current) || !PyTuple_CheckExact(stored)) return {};
    Value out{std::move(*host), {}, static_cast<Mode>(*mode), std::move(*digest), {}};
    out.current.reserve(PyTuple_GET_SIZE(current));
    for(Py_ssize_t i = 0; i < PyTuple_GET_SIZE(current); ++i) {
      auto* row = PyTuple_GET_ITEM(current, i);
      if(!tuple(row, 4)) return {};
      auto id = text(ctx, PyTuple_GET_ITEM(row, 0));
      auto schema = text(ctx, PyTuple_GET_ITEM(row, 1));
      auto readable = catalog_py_detail::strings(ctx, PyTuple_GET_ITEM(row, 2));
      auto* order = PyTuple_GET_ITEM(row, 3);
      if(!id || !schema || !readable || !PyLong_CheckExact(order)) return {};
      auto rank = PyLong_AsLongLong(order);
      if(PyErr_Occurred()) {
        PyErr_Clear();
        return {};
      }
      out.current.push_back({std::move(*id), std::move(*schema), std::move(*readable), static_cast<std::int64_t>(rank)});
    }
    out.stored.reserve(PyTuple_GET_SIZE(stored));
    for(Py_ssize_t i = 0; i < PyTuple_GET_SIZE(stored); ++i) {
      auto* row = PyTuple_GET_ITEM(stored, i);
      if(!tuple(row, 4)) return {};
      auto id = text(ctx, PyTuple_GET_ITEM(row, 0));
      auto schema = text(ctx, PyTuple_GET_ITEM(row, 1));
      auto* record = PyTuple_GET_ITEM(row, 2);
      auto* payload = PyTuple_GET_ITEM(row, 3);
      if(!id || !schema || !PyBool_Check(record) || !PyBool_Check(payload)) return {};
      out.stored.push_back({std::move(*id), std::move(*schema), record == Py_True, payload == Py_True});
    }
    return out;
  }
};
template <> struct py_backend::converter<::pal::native_v1::persistence::manifest::Receipt> {
  static PyObject* to(context_t& ctx, ::pal::native_v1::persistence::manifest::Receipt value) {
    using catalog_py_detail::strings_to;
    return history_py_detail::checked(Py_BuildValue("(iNNONNNNN)", static_cast<int>(value.code), converter<std::string>::to(ctx, std::move(value.digest)),
                                                    converter<std::string>::to(ctx, std::move(value.legacy_digest)), value.add_checklist ? Py_True : Py_False,
                                                    strings_to(ctx, value.order), converter<std::string>::to(ctx, std::move(value.module)),
                                                    strings_to(ctx, value.missing), strings_to(ctx, value.extra), strings_to(ctx, value.duplicates)));
  }
};
}
