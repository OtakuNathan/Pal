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
}
