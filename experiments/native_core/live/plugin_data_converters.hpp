#pragma once
namespace portal {
namespace plugin_data = ::pal::native_v1::config::plugin_data;
template <> struct py_backend::converter<plugin_data::Command> {
  static optional<plugin_data::Command> from(context_t& ctx, PyObject* raw) {
    using namespace plugin_data;
    if(!PyTuple_CheckExact(raw) || PyTuple_GET_SIZE(raw) < 2) return {};
    auto op = history_py_detail::integer(PyTuple_GET_ITEM(raw, 0));
    if(!op || *op > 10) return {};
    if(*op == 1) {
      if(PyTuple_GET_SIZE(raw) != 2 || !PyBool_Check(PyTuple_GET_ITEM(raw, 1))) return {};
      return Command{List{PyTuple_GET_ITEM(raw, 1) == Py_True}};
    }
    auto field = [&](int i) { return catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, i)); };
    auto id = field(1);
    if(!id) return {};
    if(*op == 0 || *op == 3 || *op == 8 || *op == 10) {
      if(PyTuple_GET_SIZE(raw) != 2) return {};
      if(*op == 0) return Command{Get{std::move(*id)}};
      if(*op == 3) return Command{Remove{std::move(*id)}};
      if(*op == 8) return Command{PreferenceGet{std::move(*id)}};
      return Command{PreferenceDelete{std::move(*id)}};
    }
    constexpr int sizes[]{2, 2, 7, 2, 4, 4, 5, 4, 2, 4, 2};
    if(PyTuple_GET_SIZE(raw) != sizes[*op]) return {};
    auto stamp = field(2);
    if(!stamp) return {};
    if(*op == 2) {
      auto entry = field(3), version = field(4), path = field(5);
      if(!entry || !version || !path || !PyBool_Check(PyTuple_GET_ITEM(raw, 6))) return {};
      return Command{
          Discover{std::move(*id), std::move(*entry), std::move(*version), std::move(*path), std::move(*stamp), PyTuple_GET_ITEM(raw, 6) == Py_True}};
    }
    if(*op == 4 || *op == 5) {
      if(!PyBool_Check(PyTuple_GET_ITEM(raw, 3))) return {};
      bool value = PyTuple_GET_ITEM(raw, 3) == Py_True;
      if(*op == 4) return Command{Enabled{std::move(*id), std::move(*stamp), value}};
      return Command{Attached{std::move(*id), std::move(*stamp), value}};
    }
    auto value = field(3);
    if(!value) return {};
    if(*op == 7) return Command{Config{std::move(*id), std::move(*stamp), std::move(*value)}};
    if(*op == 9) return Command{PreferenceSet{std::move(*id), std::move(*stamp), std::move(*value)}};
    std::optional<std::string> error;
    if(PyTuple_GET_ITEM(raw, 4) != Py_None) {
      auto converted = field(4);
      if(!converted) return {};
      error = std::move(*converted);
    }
    return Command{LoadStatus{std::move(*id), std::move(*stamp), std::move(*value), std::move(error)}};
  }
};
template <> struct py_backend::converter<plugin_data::Status> {
  static PyObject* to(context_t&, plugin_data::Status value) {
    return history_py_detail::checked(Py_BuildValue("(iiii)", static_cast<int>(value.code), value.system, value.cleanup, static_cast<int>(value.extent)));
  }
};
template <> struct py_backend::converter<plugin_data::Reply> {
  static PyObject* to(context_t& ctx, plugin_data::Reply value) {
    auto text = [&](std::string item) { return converter<std::string>::to(ctx, std::move(item)); };
    py_backend::object_ref rows(history_py_detail::checked(PyTuple_New(value.rows.size())), py_backend::ref_policy::owned);
    for(std::size_t i = 0; i < value.rows.size(); ++i) {
      auto row = std::move(value.rows[i]);
      PyTuple_SET_ITEM(rows.get(), i,
                       history_py_detail::checked(Py_BuildValue(
                           "(NNNNOONNNNN)", text(std::move(row.id)), text(std::move(row.entrypoint)), text(std::move(row.version)), text(std::move(row.path)),
                           row.enabled ? Py_True : Py_False, row.attached ? Py_True : Py_False, text(std::move(row.config)), text(std::move(row.load_status)),
                           row.error ? text(std::move(*row.error)) : Py_NewRef(Py_None), text(std::move(row.created)), text(std::move(row.updated)))));
    }
    return history_py_detail::checked(Py_BuildValue("(NNN)", converter<plugin_data::Status>::to(ctx, value.status), rows.release(),
                                                    value.preference ? text(std::move(*value.preference)) : Py_NewRef(Py_None)));
  }
};
}
