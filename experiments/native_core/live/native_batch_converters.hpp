#pragma once
// A typed immutable batch pin crossing the CPython ABI. The capsule is an
// owning value, not a borrowed table address or a mutable Python object.
namespace portal {
namespace native_batch_py_detail {
using Batch = ::pal::native_v1::ir::MessageBatch;
inline constexpr char capsule_name[] = "pal.native.message_batch.v1";
inline void destroy(PyObject* object) noexcept {
  auto* value = static_cast<Batch*>(PyCapsule_GetPointer(object, capsule_name));
  if(value) delete value;
  else PyErr_Clear();
}
}
template <> struct py_backend::converter<::pal::native_v1::ir::MessageBatch> {
  static optional<::pal::native_v1::ir::MessageBatch> from(context_t&, PyObject* value) {
    using namespace native_batch_py_detail;
    if(!PyCapsule_IsValid(value, capsule_name)) return {};
    auto* owned = static_cast<Batch*>(PyCapsule_GetPointer(value, capsule_name));
    if(!owned || !*owned) return {};
    return *owned;
  }
  static PyObject* to(context_t&, ::pal::native_v1::ir::MessageBatch value) {
    using namespace native_batch_py_detail;
    if(!value) return Py_NewRef(Py_None);
    auto pin = std::unique_ptr<Batch>(new(std::nothrow) Batch(std::move(value)));
    if(!pin) return PyErr_NoMemory();
    auto* capsule = PyCapsule_New(pin.get(), capsule_name, destroy);
    if(capsule) (void)pin.release();
    return capsule;
  }
};
}
