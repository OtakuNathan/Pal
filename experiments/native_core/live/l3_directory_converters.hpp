#pragma once
namespace portal {
template <> struct py_backend::converter<::pal::native_v1::memory::ProviderSelection> {
  using Value = ::pal::native_v1::memory::ProviderSelection;
  static optional<Value> from(context_t& ctx, PyObject* raw) {
    if(!catalog_py_detail::tuple(raw, 2)) return {};
    auto id = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 0));
    auto* flag = PyTuple_GET_ITEM(raw, 1);
    if(!id || !PyBool_Check(flag)) return {};
    return Value{std::move(*id), flag == Py_True};
  }
};
template <> struct py_backend::converter<::pal::native_v1::memory::ProviderSelectionReceipt> {
  static PyObject* to(context_t& ctx, ::pal::native_v1::memory::ProviderSelectionReceipt value) {
    return history_py_detail::checked(Py_BuildValue("(iN)", static_cast<int>(value.code), converter<std::string>::to(ctx, std::move(value.id))));
  }
};
}
