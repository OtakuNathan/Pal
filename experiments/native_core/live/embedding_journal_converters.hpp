#pragma once
namespace portal {
template <> struct py_backend::converter<::pal::native_v1::memory::embedding_journal::Receipt> {
  using Value = ::pal::native_v1::memory::embedding_journal::Receipt;
  static PyObject* to(context_t& ctx, Value value) {
    return history_py_detail::checked(Py_BuildValue("(iiiiNN)", static_cast<int>(value.stage), value.system, value.cleanup, static_cast<int>(value.extent),
                                                    converter<std::string>::to(ctx, std::move(value.token)),
                                                    converter<std::string>::to(ctx, std::move(value.record))));
  }
};
}
