#pragma once
namespace portal {
template <> struct py_backend::converter<::pal::native_v1::memory::active_fence::Receipt> {
  using Value = ::pal::native_v1::memory::active_fence::Receipt;
  static PyObject* to(context_t& ctx, Value value) {
    return history_py_detail::checked(Py_BuildValue("(iiiiiiiiON)", static_cast<int>(value.stage), value.system, value.sqlite, value.cleanup,
                                                    value.compensation_error, static_cast<int>(value.guard), static_cast<int>(value.catalogue),
                                                    static_cast<int>(value.restored), value.held ? Py_True : Py_False,
                                                    converter<std::string>::to(ctx, std::move(value.generation))));
  }
};
}
