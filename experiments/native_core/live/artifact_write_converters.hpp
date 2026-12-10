#pragma once
namespace portal {
template <> struct py_backend::converter<artifact_read_py::Mutation> {
  static optional<artifact_read_py::Mutation> from(context_t& ctx, PyObject* raw) {
    if(!PyTuple_CheckExact(raw)) return {};
    artifact_read_py::Mutation value;
    const auto size = PyTuple_GET_SIZE(raw);
    if(size > 18) return {};
    value.fields.reserve(static_cast<std::size_t>(size));
    for(Py_ssize_t i = 0; i < size; ++i) {
      auto* item = PyTuple_GET_ITEM(raw, i);
      if(PyUnicode_CheckExact(item)) {
        auto text = converter<std::string>::from(ctx, item);
        if(!text) return {};
        value.fields.emplace_back(std::move(*text));
      } else if(PyLong_CheckExact(item)) {
        auto number = PyLong_AsLongLong(item);
        if(number == -1 && PyErr_Occurred()) return {};
        value.fields.emplace_back(static_cast<std::int64_t>(number));
      } else return {};
    }
    return value;
  }
};
template <> struct py_backend::converter<artifact_read_py::WriteReceipt> {
  static PyObject* to(context_t& ctx, artifact_read_py::WriteReceipt value) {
    py_backend::object_ref read(history_py_detail::checked(converter<artifact_read_py::Receipt>::to(ctx, {value.code, value.system, std::move(value.rows)})),
                                py_backend::ref_policy::owned);
    auto* rows = PyTuple_GET_ITEM(read.get(), 2);
    return history_py_detail::checked(Py_BuildValue("(iiiiLO)", static_cast<int>(value.code), value.system, value.cleanup, static_cast<int>(value.extent),
                                                    static_cast<long long>(value.count), rows));
  }
};
}
