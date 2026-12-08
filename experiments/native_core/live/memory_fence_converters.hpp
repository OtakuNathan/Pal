#pragma once
namespace portal {
template <> struct py_backend::converter<::pal::native_v1::memory::fence::Receipt> {
  using Value = ::pal::native_v1::memory::fence::Receipt;
  static PyObject* to(context_t& ctx, Value value) {
    return history_py_detail::checked(Py_BuildValue("(iiiiiiN)", static_cast<int>(value.stage), value.system, value.sqlite, value.cleanup,
                                                    static_cast<int>(value.guard), static_cast<int>(value.catalogue),
                                                    converter<std::string>::to(ctx, std::move(value.generation))));
  }
};
}
