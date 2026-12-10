#pragma once
namespace portal {
template <> struct py_backend::converter<::pal::native_v1::history::role_memory_source::Receipt> {
  using Receipt = ::pal::native_v1::history::role_memory_source::Receipt;
  static PyObject* to(context_t&, Receipt value) {
    return history_py_detail::checked(
        Py_BuildValue("(iiii)", static_cast<int>(value.code), static_cast<int>(value.stage), value.sqlite_code, value.system_code));
  }
};
}
