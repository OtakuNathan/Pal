#pragma once
namespace portal {
namespace human_protocol = ::pal::native_v1::control;
template <> struct py_backend::converter<human_protocol::HumanCommandInput> {
  static optional<human_protocol::HumanCommandInput> from(context_t& ctx, PyObject* raw) {
    if(!catalog_py_detail::tuple(raw, 7) || !PyBool_Check(PyTuple_GET_ITEM(raw, 5))) return {};
    std::array<std::string, 5> fields;
    for(std::size_t i = 0; i < fields.size(); ++i) {
      auto value = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, i));
      if(!value) return {};
      fields[i] = std::move(*value);
    }
    auto argv = catalog_py_detail::strings(ctx, PyTuple_GET_ITEM(raw, 6));
    if(!argv) return {};
    return human_protocol::HumanCommandInput{std::move(fields[0]), std::move(fields[1]), std::move(fields[2]),
                                             std::move(fields[3]), std::move(fields[4]), PyTuple_GET_ITEM(raw, 5) == Py_True,
                                             std::move(*argv)};
  }
};
template <> struct py_backend::converter<human_protocol::ScopeInput> {
  static optional<human_protocol::ScopeInput> from(context_t& ctx, PyObject* raw) {
    if(!catalog_py_detail::tuple(raw, 4)) return {};
    auto endpoint = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 0));
    if(!endpoint) return {};
    auto mapping = [&](PyObject* values) -> std::optional<std::vector<human_protocol::ScopeField>> {
      if(!PyTuple_CheckExact(values)) return {};
      std::vector<human_protocol::ScopeField> result;
      result.reserve(PyTuple_GET_SIZE(values));
      for(Py_ssize_t i = 0; i < PyTuple_GET_SIZE(values); ++i) {
        auto* row = PyTuple_GET_ITEM(values, i);
        if(!catalog_py_detail::tuple(row, 2)) return {};
        auto key = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(row, 0)), text = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(row, 1));
        if(!key || !text) return {};
        result.push_back({std::move(*key), std::move(*text)});
      }
      return result;
    };
    auto target = mapping(PyTuple_GET_ITEM(raw, 1)), payload = mapping(PyTuple_GET_ITEM(raw, 2));
    if(!target || !payload) return {};
    std::optional<std::vector<human_protocol::ScopeScalar>> fallback;
    if(PyTuple_GET_ITEM(raw, 3) != Py_None) {
      auto values = mapping(PyTuple_GET_ITEM(raw, 3));
      if(!values) return {};
      fallback.emplace();
      for(auto& value : *values) fallback->push_back({std::move(value.key), std::move(value.text)});
    }
    return human_protocol::ScopeInput{std::move(*endpoint), std::move(*target), std::move(*payload), std::move(fallback)};
  }
};
template <> struct py_backend::converter<human_protocol::ScopeResult> {
  static PyObject* to(context_t& ctx, human_protocol::ScopeResult value) {
    return history_py_detail::checked(Py_BuildValue("(iN)", static_cast<int>(value.code), converter<std::string>::to(ctx, std::move(value.scope))));
  }
};
}
