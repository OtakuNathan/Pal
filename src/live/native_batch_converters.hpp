#pragma once
#include "pal_native/batch_series.hpp"
// A typed immutable batch pin crossing the CPython ABI. The capsule is an
// owning value, not a borrowed table address or a mutable Python object.
namespace portal {
namespace compact_output_py_detail {
using Pin = ::pal::native_v1::model::replay::CompactOutputPin;
inline constexpr char name[] = "pal.native.compact_output.v1";
inline Pin* get(PyObject* value) noexcept {
    if (!PyCapsule_IsValid(value, name))
        return nullptr;
    auto* pin = static_cast<Pin*>(PyCapsule_GetPointer(value, name));
    return pin && pin->value ? pin : nullptr;
}
}
template <> struct py_backend::converter<::pal::native_v1::model::replay::CompactOutputPin> {
    using Pin = compact_output_py_detail::Pin;
    static optional<Pin> from(context_t&, PyObject* value) {
        if (auto* pin = compact_output_py_detail::get(value))
            return *pin;
        return {};
    }
    static PyObject* to(context_t&, Pin value) {
        if (!value.value) {
            PyErr_SetString(PyExc_ValueError, "missing compact output");
            return nullptr;
        }
        auto pin = std::unique_ptr<Pin>(new (std::nothrow) Pin(std::move(value)));
        if (!pin)
            return PyErr_NoMemory();
        auto* capsule =
            PyCapsule_New(pin.get(), compact_output_py_detail::name,
                          [](PyObject* object) { delete compact_output_py_detail::get(object); });
        if (capsule)
            (void)pin.release();
        return capsule;
    }
};
namespace compact_marker_py_detail {
using Pin = ::pal::native_v1::model::replay::CompactMarkerPin;
inline constexpr char name[] = "pal.native.compact_marker.v1";
inline Pin* get(PyObject* value) noexcept {
    if (!PyCapsule_IsValid(value, name))
        return nullptr;
    auto* pin = static_cast<Pin*>(PyCapsule_GetPointer(value, name));
    return pin && pin->value ? pin : nullptr;
}
}
template <> struct py_backend::converter<::pal::native_v1::model::replay::CompactMarkerPin> {
    using Pin = compact_marker_py_detail::Pin;
    static optional<Pin> from(context_t&, PyObject* value) {
        if (auto* pin = compact_marker_py_detail::get(value))
            return *pin;
        return {};
    }
    static PyObject* to(context_t&, Pin value) {
        if (!value.value) {
            PyErr_SetString(PyExc_ValueError, "missing compact marker");
            return nullptr;
        }
        auto pin = std::unique_ptr<Pin>(new (std::nothrow) Pin(std::move(value)));
        if (!pin)
            return PyErr_NoMemory();
        auto* capsule =
            PyCapsule_New(pin.get(), compact_marker_py_detail::name,
                          [](PyObject* object) { delete compact_marker_py_detail::get(object); });
        if (capsule)
            (void)pin.release();
        return capsule;
    }
};
namespace native_batch_py_detail {
using Batch = ::pal::native_v1::ir::MessageBatch;
inline constexpr char capsule_name[] = "pal.native.message_batch.v1";
inline void destroy(PyObject* object) noexcept {
    auto* value = static_cast<Batch*>(PyCapsule_GetPointer(object, capsule_name));
    if (value)
        delete value;
    else
        PyErr_Clear();
}
}
template <> struct py_backend::converter<::pal::native_v1::ir::MessageBatch> {
    static optional<::pal::native_v1::ir::MessageBatch> from(context_t&, PyObject* value) {
        using namespace native_batch_py_detail;
        if (!PyCapsule_IsValid(value, capsule_name))
            return {};
        auto* owned = static_cast<Batch*>(PyCapsule_GetPointer(value, capsule_name));
        if (!owned || !*owned)
            return {};
        return *owned;
    }
    static PyObject* to(context_t&, ::pal::native_v1::ir::MessageBatch value) {
        using namespace native_batch_py_detail;
        if (!value)
            return Py_NewRef(Py_None);
        auto pin = std::unique_ptr<Batch>(new (std::nothrow) Batch(std::move(value)));
        if (!pin)
            return PyErr_NoMemory();
        auto* capsule = PyCapsule_New(pin.get(), capsule_name, destroy);
        if (capsule)
            (void)pin.release();
        return capsule;
    }
};
namespace batch_series_py_detail {
using Series = ::pal::native_v1::ir::BatchSeries;
inline constexpr char name[] = "pal.native.batch_series.v1";
inline Series* read(PyObject* value) noexcept {
    if (!PyCapsule_IsValid(value, name))
        return nullptr;
    auto* series = static_cast<Series*>(PyCapsule_GetPointer(value, name));
    return series && *series ? series : nullptr;
}
}
template <> struct py_backend::converter<::pal::native_v1::ir::BatchSeries> {
    using Series = batch_series_py_detail::Series;
    static optional<Series> from(context_t&, PyObject* value) {
        if (auto* series = batch_series_py_detail::read(value))
            return *series;
        return {};
    }
    static PyObject* to(context_t&, Series value) {
        if (!value) {
            PyErr_SetString(PyExc_ValueError, "missing native batch series");
            return nullptr;
        }
        auto owned = std::unique_ptr<Series>(new (std::nothrow) Series(std::move(value)));
        if (!owned)
            return PyErr_NoMemory();
        auto* capsule =
            PyCapsule_New(owned.get(), batch_series_py_detail::name,
                          [](PyObject* item) { delete batch_series_py_detail::read(item); });
        if (capsule)
            (void)owned.release();
        return capsule;
    }
};
namespace frozen_input_py_detail {
using Batch = ::pal::native_v1::ir::FrozenInput;
inline constexpr char capsule_name[] = "pal.native.frozen_input.v2";
inline void destroy(PyObject* object) noexcept {
    auto* value = static_cast<Batch*>(PyCapsule_GetPointer(object, capsule_name));
    if (value)
        delete value;
    else
        PyErr_Clear();
}
}
template <> struct py_backend::converter<::pal::native_v1::ir::FrozenInput> {
    static optional<::pal::native_v1::ir::FrozenInput> from(context_t&, PyObject* value) {
        using namespace frozen_input_py_detail;
        if (!PyCapsule_IsValid(value, capsule_name))
            return {};
        auto* owned = static_cast<Batch*>(PyCapsule_GetPointer(value, capsule_name));
        if (!owned || !*owned)
            return {};
        return *owned;
    }
    static PyObject* to(context_t&, ::pal::native_v1::ir::FrozenInput value) {
        using namespace frozen_input_py_detail;
        if (!value)
            return Py_NewRef(Py_None);
        auto pin = std::unique_ptr<Batch>(new (std::nothrow) Batch(std::move(value)));
        if (!pin)
            return PyErr_NoMemory();
        auto* capsule = PyCapsule_New(pin.get(), capsule_name, destroy);
        if (capsule)
            (void)pin.release();
        return capsule;
    }
};
namespace active_input_py_detail {
using Input = ::pal::native_v1::ir::ActiveInput;
inline constexpr char capsule_name[] = "pal.native.active_input.v1";
inline void destroy(PyObject* object) noexcept {
    auto* value = static_cast<Input*>(PyCapsule_GetPointer(object, capsule_name));
    if (value)
        delete value;
    else
        PyErr_Clear();
}
}
template <> struct py_backend::converter<::pal::native_v1::ir::ActiveInput> {
    using Input = ::pal::native_v1::ir::ActiveInput;
    static optional<Input> from(context_t&, PyObject* value) {
        using namespace active_input_py_detail;
        if (!PyCapsule_IsValid(value, capsule_name))
            return {};
        auto* owned = static_cast<Input*>(PyCapsule_GetPointer(value, capsule_name));
        if (!owned || !*owned)
            return {};
        return *owned;
    }
    static PyObject* to(context_t&, Input value) {
        using namespace active_input_py_detail;
        if (!value)
            return Py_NewRef(Py_None);
        auto pin = std::unique_ptr<Input>(new (std::nothrow) Input(std::move(value)));
        if (!pin)
            return PyErr_NoMemory();
        auto* capsule = PyCapsule_New(pin.get(), capsule_name, destroy);
        if (capsule)
            (void)pin.release();
        return capsule;
    }
};
namespace native_tools_py_detail {
using Batch = ::pal::native_v1::ir::ToolBatch;
inline constexpr char capsule_name[] = "pal.native.tool_batch.v2";
inline void destroy(PyObject* object) noexcept {
    auto* value = static_cast<Batch*>(PyCapsule_GetPointer(object, capsule_name));
    if (value)
        delete value;
    else
        PyErr_Clear();
}
}
template <> struct py_backend::converter<::pal::native_v1::ir::ToolBatch> {
    static optional<::pal::native_v1::ir::ToolBatch> from(context_t&, PyObject* value) {
        using namespace native_tools_py_detail;
        if (!PyCapsule_IsValid(value, capsule_name))
            return {};
        auto* owned = static_cast<Batch*>(PyCapsule_GetPointer(value, capsule_name));
        if (!owned || !*owned)
            return {};
        return *owned;
    }
    static PyObject* to(context_t&, ::pal::native_v1::ir::ToolBatch value) {
        using namespace native_tools_py_detail;
        if (!value)
            return Py_NewRef(Py_None);
        auto pin = std::unique_ptr<Batch>(new (std::nothrow) Batch(std::move(value)));
        if (!pin)
            return PyErr_NoMemory();
        auto* capsule = PyCapsule_New(pin.get(), capsule_name, destroy);
        if (capsule)
            (void)pin.release();
        return capsule;
    }
};
template <>
struct py_backend::converter<::pal::native_v1::ir::Result<::pal::native_v1::ir::ToolBatch>> {
    static PyObject* to(context_t& ctx,
                        ::pal::native_v1::ir::Result<::pal::native_v1::ir::ToolBatch> value) {
        namespace ir = ::pal::native_v1::ir;
        if (auto* error = std::get_if<ir::Error>(&value))
            return Py_BuildValue("(isO)", 1 + static_cast<int>(error->kind),
                                 error->diagnostic.data(), Py_None);
        auto* pin = converter<ir::ToolBatch>::to(ctx, std::move(std::get<0>(value)));
        return pin ? Py_BuildValue("(isN)", 0, "", pin) : nullptr;
    }
};
namespace native_response_py_detail {
using Response = ::pal::native_v1::ir::ResponseRef;
inline constexpr char capsule_name[] = "pal.native.response.v1";
inline void destroy(PyObject* object) noexcept {
    auto* value = static_cast<Response*>(PyCapsule_GetPointer(object, capsule_name));
    if (value)
        delete value;
    else
        PyErr_Clear();
}
}
template <> struct py_backend::converter<::pal::native_v1::ir::ResponseRef> {
    static optional<::pal::native_v1::ir::ResponseRef> from(context_t&, PyObject* value) {
        using namespace native_response_py_detail;
        if (!PyCapsule_IsValid(value, capsule_name))
            return {};
        auto* pin = static_cast<Response*>(PyCapsule_GetPointer(value, capsule_name));
        if (!pin || !*pin)
            return {};
        return *pin;
    }
    static PyObject* to(context_t&, ::pal::native_v1::ir::ResponseRef value) {
        using namespace native_response_py_detail;
        if (!value)
            return Py_NewRef(Py_None);
        auto pin = std::unique_ptr<Response>(new (std::nothrow) Response(std::move(value)));
        if (!pin)
            return PyErr_NoMemory();
        auto* capsule = PyCapsule_New(pin.get(), capsule_name, destroy);
        if (capsule)
            (void)pin.release();
        return capsule;
    }
};

namespace native_wire_description_py_detail {
using Pin = ::pal::native_v1::ir::WireDescriptionRef;
inline constexpr char capsule_name[] = "pal.native.wire_description.v1";
inline Pin* get(PyObject* value) noexcept {
    if (!PyCapsule_IsValid(value, capsule_name))
        return nullptr;
    auto* pin = static_cast<Pin*>(PyCapsule_GetPointer(value, capsule_name));
    return pin && *pin ? pin : nullptr;
}
inline void destroy(PyObject* object) noexcept {
    delete get(object);
}
}
template <> struct py_backend::converter<::pal::native_v1::ir::WireDescriptionRef> {
    using Pin = ::pal::native_v1::ir::WireDescriptionRef;
    static optional<Pin> from(context_t&, PyObject* value) {
        if (auto* pin = native_wire_description_py_detail::get(value))
            return *pin;
        return {};
    }
    static PyObject* to(context_t&, Pin value) {
        if (!value)
            return Py_NewRef(Py_None);
        auto pin = std::unique_ptr<Pin>(new (std::nothrow) Pin(std::move(value)));
        if (!pin)
            return PyErr_NoMemory();
        auto* capsule = PyCapsule_New(pin.get(), native_wire_description_py_detail::capsule_name,
                                      native_wire_description_py_detail::destroy);
        if (capsule)
            (void)pin.release();
        return capsule;
    }
};

namespace native_delta_py_detail {
using Delta = ::pal::native_v1::ir::AssistantDeltaRef;
inline constexpr char capsule_name[] = "pal.native.assistant_delta.v1";
inline void destroy(PyObject* object) noexcept {
    auto* value = static_cast<Delta*>(PyCapsule_GetPointer(object, capsule_name));
    if (value)
        delete value;
    else
        PyErr_Clear();
}
}
template <> struct py_backend::converter<::pal::native_v1::ir::AssistantDeltaRef> {
    static optional<::pal::native_v1::ir::AssistantDeltaRef> from(context_t&, PyObject* value) {
        using namespace native_delta_py_detail;
        if (!PyCapsule_IsValid(value, capsule_name))
            return {};
        auto* pin = static_cast<Delta*>(PyCapsule_GetPointer(value, capsule_name));
        if (!pin || !*pin)
            return {};
        return *pin;
    }
    static PyObject* to(context_t&, ::pal::native_v1::ir::AssistantDeltaRef value) {
        using namespace native_delta_py_detail;
        if (!value)
            return Py_NewRef(Py_None);
        auto pin = std::unique_ptr<Delta>(new (std::nothrow) Delta(std::move(value)));
        if (!pin)
            return PyErr_NoMemory();
        auto* capsule = PyCapsule_New(pin.get(), capsule_name, destroy);
        if (capsule)
            (void)pin.release();
        return capsule;
    }
};

namespace native_preview_py_detail {
using Preview = ::pal::native_v1::ir::AssistantPreviewRef;
inline constexpr char capsule_name[] = "pal.native.assistant_preview.v1";
inline void destroy(PyObject* object) noexcept {
    auto* value = static_cast<Preview*>(PyCapsule_GetPointer(object, capsule_name));
    if (value)
        delete value;
    else
        PyErr_Clear();
}
}
template <> struct py_backend::converter<::pal::native_v1::ir::AssistantPreviewRef> {
    static optional<::pal::native_v1::ir::AssistantPreviewRef> from(context_t&, PyObject* value) {
        using namespace native_preview_py_detail;
        if (!PyCapsule_IsValid(value, capsule_name))
            return {};
        auto* pin = static_cast<Preview*>(PyCapsule_GetPointer(value, capsule_name));
        if (!pin || !*pin)
            return {};
        return *pin;
    }
    static PyObject* to(context_t&, ::pal::native_v1::ir::AssistantPreviewRef value) {
        using namespace native_preview_py_detail;
        if (!value)
            return Py_NewRef(Py_None);
        auto pin = std::unique_ptr<Preview>(new (std::nothrow) Preview(std::move(value)));
        if (!pin)
            return PyErr_NoMemory();
        auto* capsule = PyCapsule_New(pin.get(), capsule_name, destroy);
        if (capsule)
            (void)pin.release();
        return capsule;
    }
};

}
