#pragma once
namespace portal {
template <> struct py_backend::converter<::pal::native_v1::history::role_checkpoint_auth::Receipt> {
  using Receipt = ::pal::native_v1::history::role_checkpoint_auth::Receipt;
  static PyObject* to(context_t& ctx, Receipt value) {
    ::pal::native_v1::security::fernet::Cleansed private_text(std::move(value.plaintext));
    // Convert directly into the language-owned string, and erase the
    // detached native plaintext buffer when this ABI scope ends.
    auto* opened = PyUnicode_DecodeUTF8(private_text.value.data(), static_cast<Py_ssize_t>(private_text.value.size()), "strict");
    if(!opened) return history_py_detail::checked(opened);
    return history_py_detail::checked(Py_BuildValue("(iNN)", static_cast<int>(value.code), opened, converter<std::string>::to(ctx, std::move(value.field))));
  }
};
template <> struct py_backend::converter<::pal::native_v1::history::role_checkpoint_auth::SealReceipt> {
  using Receipt = ::pal::native_v1::history::role_checkpoint_auth::SealReceipt;
  static PyObject* to(context_t& ctx, Receipt value) {
    return history_py_detail::checked(Py_BuildValue("(iiNN)", static_cast<int>(value.code), value.system,
                                                    converter<std::string>::to(ctx, std::move(value.envelope)),
                                                    converter<std::string>::to(ctx, std::move(value.field))));
  }
};
template <> struct py_backend::converter<::pal::native_v1::history::role_checkpoint_file::Receipt> {
  using Receipt = ::pal::native_v1::history::role_checkpoint_file::Receipt;
  static PyObject* to(context_t& ctx, Receipt value) {
    return history_py_detail::checked(Py_BuildValue("(iiiiiN)", static_cast<int>(value.code), static_cast<int>(value.stage), value.system,
                                                    static_cast<int>(value.extent), value.cleanup, converter<std::string>::to(ctx, std::move(value.raw))));
  }
};
template <> struct py_backend::converter<::pal::native_v1::history::role_checkpoint_file::InventoryReceipt> {
  using Receipt = ::pal::native_v1::history::role_checkpoint_file::InventoryReceipt;
  static PyObject* to(context_t& ctx, Receipt value) {
    py_backend::object_ref receipt(converter<::pal::native_v1::history::role_checkpoint_file::Receipt>::to(ctx, std::move(value.status)),
                                   py_backend::ref_policy::owned);
    py_backend::object_ref sessions(history_py_detail::checked(PyTuple_New(static_cast<Py_ssize_t>(value.sessions.size()))), py_backend::ref_policy::owned);
    for(std::size_t i = 0; i < value.sessions.size(); ++i)
      PyTuple_SET_ITEM(sessions.get(), static_cast<Py_ssize_t>(i), history_py_detail::checked(converter<std::string>::to(ctx, std::move(value.sessions[i]))));
    return history_py_detail::checked(Py_BuildValue("(NN)", receipt.release(), sessions.release()));
  }
};
}
