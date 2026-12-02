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
namespace native_response_py_detail {
using Response = ::pal::native_v1::ir::ResponseRef;
inline constexpr char capsule_name[] = "pal.native.response.v1";
inline void destroy(PyObject* object) noexcept {
  auto* value = static_cast<Response*>(PyCapsule_GetPointer(object, capsule_name));
  if(value) delete value;
  else PyErr_Clear();
}
}
template <> struct py_backend::converter<::pal::native_v1::ir::ResponseRef> {
  static optional<::pal::native_v1::ir::ResponseRef> from(context_t&, PyObject* value) {
    using namespace native_response_py_detail;
    if(!PyCapsule_IsValid(value, capsule_name)) return {};
    auto* pin = static_cast<Response*>(PyCapsule_GetPointer(value, capsule_name));
    if(!pin || !*pin) return {};
    return *pin;
  }
  static PyObject* to(context_t&, ::pal::native_v1::ir::ResponseRef value) {
    using namespace native_response_py_detail;
    if(!value) return Py_NewRef(Py_None);
    auto pin = std::unique_ptr<Response>(new(std::nothrow) Response(std::move(value)));
    if(!pin) return PyErr_NoMemory();
    auto* capsule = PyCapsule_New(pin.get(), capsule_name, destroy);
    if(capsule) (void)pin.release();
    return capsule;
  }
};

namespace native_delta_py_detail {
using Delta = ::pal::native_v1::ir::AssistantDeltaRef;
inline constexpr char capsule_name[] = "pal.native.assistant_delta.v1";
inline void destroy(PyObject* object) noexcept {
  auto* value = static_cast<Delta*>(PyCapsule_GetPointer(object, capsule_name));
  if(value) delete value;
  else PyErr_Clear();
}
}
template <> struct py_backend::converter<::pal::native_v1::ir::AssistantDeltaRef> {
  static optional<::pal::native_v1::ir::AssistantDeltaRef> from(context_t&, PyObject* value) {
    using namespace native_delta_py_detail;
    if(!PyCapsule_IsValid(value, capsule_name)) return {};
    auto* pin = static_cast<Delta*>(PyCapsule_GetPointer(value, capsule_name));
    if(!pin || !*pin) return {};
    return *pin;
  }
  static PyObject* to(context_t&, ::pal::native_v1::ir::AssistantDeltaRef value) {
    using namespace native_delta_py_detail;
    if(!value) return Py_NewRef(Py_None);
    auto pin = std::unique_ptr<Delta>(new(std::nothrow) Delta(std::move(value)));
    if(!pin) return PyErr_NoMemory();
    auto* capsule = PyCapsule_New(pin.get(), capsule_name, destroy);
    if(capsule) (void)pin.release();
    return capsule;
  }
};

namespace native_preview_py_detail {
using Preview = ::pal::native_v1::ir::AssistantPreviewRef;
inline constexpr char capsule_name[] = "pal.native.assistant_preview.v1";
inline void destroy(PyObject* object) noexcept {
  auto* value = static_cast<Preview*>(PyCapsule_GetPointer(object, capsule_name));
  if(value) delete value;
  else PyErr_Clear();
}
}
template <> struct py_backend::converter<::pal::native_v1::ir::AssistantPreviewRef> {
  static optional<::pal::native_v1::ir::AssistantPreviewRef> from(context_t&, PyObject* value) {
    using namespace native_preview_py_detail;
    if(!PyCapsule_IsValid(value, capsule_name)) return {};
    auto* pin = static_cast<Preview*>(PyCapsule_GetPointer(value, capsule_name));
    if(!pin || !*pin) return {};
    return *pin;
  }
  static PyObject* to(context_t&, ::pal::native_v1::ir::AssistantPreviewRef value) {
    using namespace native_preview_py_detail;
    if(!value) return Py_NewRef(Py_None);
    auto pin = std::unique_ptr<Preview>(new(std::nothrow) Preview(std::move(value)));
    if(!pin) return PyErr_NoMemory();
    auto* capsule = PyCapsule_New(pin.get(), capsule_name, destroy);
    if(capsule) (void)pin.release();
    return capsule;
  }
};

}
