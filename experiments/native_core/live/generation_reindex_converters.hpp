#pragma once
namespace portal {
template <> struct py_backend::converter<::pal::native_v1::memory::reindex::Receipt> {
  using Value = ::pal::native_v1::memory::reindex::Receipt;
  using Fence = ::pal::native_v1::memory::active_fence::Receipt;
  static PyObject* to(context_t& ctx, Value value) {
    auto convert = [&](std::optional<Fence> item) { return item ? converter<Fence>::to(ctx, std::move(*item)) : Py_NewRef(Py_None); };
    return history_py_detail::checked(Py_BuildValue("(iiiiiiNNNN)", static_cast<int>(value.stage), value.system, value.sqlite, value.cleanup,
                                                    static_cast<int>(value.candidate), static_cast<int>(value.catalogue), convert(std::move(value.acquired)),
                                                    convert(std::move(value.released)), converter<std::string>::to(ctx, std::move(value.generation)),
                                                    converter<std::string>::to(ctx, std::move(value.table))));
  }
};
}
