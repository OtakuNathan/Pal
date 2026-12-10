#pragma once
namespace portal {
namespace artifact_read_py = ::pal::native_v1::artifact::read_repository;
template <> struct py_backend::converter<artifact_read_py::Receipt> {
  static PyObject* to(context_t& ctx, artifact_read_py::Receipt value) {
    py_backend::object_ref rows(history_py_detail::checked(PyTuple_New(static_cast<Py_ssize_t>(value.rows.size()))), py_backend::ref_policy::owned);
    for(std::size_t i = 0; i < value.rows.size(); ++i) {
      auto& source = value.rows[i];
      py_backend::object_ref row(history_py_detail::checked(PyTuple_New(static_cast<Py_ssize_t>(source.size()))), py_backend::ref_policy::owned);
      for(std::size_t j = 0; j < source.size(); ++j) {
        auto scalar = std::visit(
            [&](auto item) {
              if constexpr(std::is_same_v<decltype(item), std::string>) return history_py_detail::checked(converter<std::string>::to(ctx, std::move(item)));
              else return history_py_detail::checked(PyLong_FromLongLong(static_cast<long long>(item)));
            },
            std::move(source[j]));
        PyTuple_SET_ITEM(row.get(), static_cast<Py_ssize_t>(j), scalar);
      }
      PyTuple_SET_ITEM(rows.get(), static_cast<Py_ssize_t>(i), row.release());
    }
    return history_py_detail::checked(Py_BuildValue("(iiN)", static_cast<int>(value.code), value.system, rows.release()));
  }
};
}
