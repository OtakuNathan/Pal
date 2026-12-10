#pragma once
namespace portal {
namespace role_settings_py = ::pal::native_v1::model::role_settings;
template <> struct py_backend::converter<role_settings_py::Command> {
  static optional<role_settings_py::Command> from(context_t& ctx, PyObject* raw) {
    using namespace catalog_py_detail;
    if(!tuple(raw, 5)) return {};
    auto op = history_py_detail::integer(PyTuple_GET_ITEM(raw, 0));
    auto ticket = history_py_detail::integer(PyTuple_GET_ITEM(raw, 1));
    auto key = text(ctx, PyTuple_GET_ITEM(raw, 2));
    auto* source = PyTuple_GET_ITEM(raw, 3);
    auto* seed = PyTuple_GET_ITEM(raw, 4);
    if(!op || *op > static_cast<unsigned>(role_settings_py::Operation::rollback) || !ticket || !key || !PyTuple_CheckExact(seed)) return {};
    role_settings_py::Command value{static_cast<role_settings_py::Operation>(*op), *ticket, std::move(*key)};
    if(source != Py_None) {
      auto item = text(ctx, source);
      if(!item) return {};
      value.value = std::move(*item);
    }
    value.seed.reserve(static_cast<std::size_t>(PyTuple_GET_SIZE(seed)));
    for(Py_ssize_t i = 0; i < PyTuple_GET_SIZE(seed); ++i) {
      auto* row = PyTuple_GET_ITEM(seed, i);
      if(!tuple(row, 2)) return {};
      auto name = text(ctx, PyTuple_GET_ITEM(row, 0));
      if(!name) return {};
      auto* entry = PyTuple_GET_ITEM(row, 1);
      std::optional<std::string> datum;
      if(entry != Py_None) {
        auto read = text(ctx, entry);
        if(!read) return {};
        datum = std::move(*read);
      }
      value.seed.push_back({std::move(*name), std::move(datum)});
    }
    return value;
  }
};
template <> struct py_backend::converter<role_settings_py::Reply> {
  static PyObject* to(context_t& ctx, role_settings_py::Reply value) {
    auto* entry = value.value ? history_py_detail::checked(converter<std::string>::to(ctx, std::move(*value.value))) : Py_NewRef(Py_None);
    return history_py_detail::checked(Py_BuildValue("(iiNKN)", static_cast<int>(value.status.code), value.status.sqlite_code, entry,
                                                    static_cast<unsigned long long>(value.ticket), PyBool_FromLong(value.existed)));
  }
};
}
