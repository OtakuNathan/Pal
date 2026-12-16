#pragma once
namespace portal {
template <> struct py_backend::converter<::pal::native_v1::history::InterjectionMember> {
    static optional<::pal::native_v1::history::InterjectionMember> from(context_t& ctx,
                                                                        PyObject* row) {
        using namespace ::pal::native_v1::history;
        if (!PyTuple_CheckExact(row))
            return {};
        auto width = PyTuple_GET_SIZE(row);
        // Authored schema errors are reported at the ordered publication boundary.
        if (width == 0)
            return InterjectionMember{InvalidIngress{}, {}};
        if (width != 2 && width != 4 && width != 5)
            return {};
        auto read = [&](Py_ssize_t index) {
            return converter<std::string>::from(ctx, PyTuple_GET_ITEM(row, index));
        };
        auto stamp = read(0), body = read(1);
        if (!stamp || !body)
            return InterjectionMember{InvalidIngress{}, {}};
        if (width == 2)
            return InterjectionMember{std::move(*body), std::move(*stamp)};
        auto text = read(2), meta = read(3);
        if (!text || !meta)
            return InterjectionMember{InvalidIngress{}, {}};
        IngressText authored{std::move(*body), std::move(*text), std::move(*meta)};
        if (width == 5) {
            auto kind = read(4);
            if (!kind)
                return InterjectionMember{InvalidIngress{}, {}};
            authored.semantic_kind = std::move(*kind);
        }
        return InterjectionMember{std::move(authored), std::move(*stamp)};
    }
};
namespace ingress_py_detail {
using Body = ::pal::native_v1::history::RegisteredBody;
inline constexpr char body_name[] = "pal.native.registered_body.v1";
inline void destroy_body(PyObject* value) noexcept {
    delete static_cast<Body*>(PyCapsule_GetPointer(value, body_name));
}
}
template <> struct py_backend::converter<ingress_py_detail::Body> {
    using Body = ingress_py_detail::Body;
    static optional<Body> from(context_t&, PyObject* raw) {
        if (!PyCapsule_IsValid(raw, ingress_py_detail::body_name))
            return {};
        return *static_cast<Body const*>(PyCapsule_GetPointer(raw, ingress_py_detail::body_name));
    }
    static PyObject* to(context_t&, Body value) {
        auto pin = std::unique_ptr<Body>(new (std::nothrow) Body(std::move(value)));
        if (!pin)
            return PyErr_NoMemory();
        auto* capsule =
            PyCapsule_New(pin.get(), ingress_py_detail::body_name, ingress_py_detail::destroy_body);
        if (capsule)
            (void)pin.release();
        return capsule;
    }
};
template <> struct py_backend::converter<pal_live::PinnedBody> {
    static PyObject* to(context_t& ctx, pal_live::PinnedBody pin) {
        bool valid = !std::holds_alternative<::pal::native_v1::history::InvalidIngress>(
            pin.value->message.input);
        auto handle = converter<ingress_py_detail::Body>::to(ctx, std::move(pin.value));
        if (!handle)
            return nullptr;
        return Py_BuildValue("(NO)", handle, valid ? Py_True : Py_False);
    }
};
template <> struct py_backend::converter<pal_live::BodyRead> {
    static PyObject* to(context_t& ctx, pal_live::BodyRead const& body) {
        auto const& member = body.value->message;
        auto const* text = std::get_if<::pal::native_v1::history::IngressText>(&member.input);
        auto const* encoded = std::get_if<std::string>(&member.input);
        if (!text && !encoded) {
            PyErr_SetString(PyExc_ValueError, "invalid registered interjection body");
            return nullptr;
        }
        object_ref row(history_py_detail::checked(PyTuple_New(text ? 4 : 2)), ref_policy::owned);
        auto field = [&](Py_ssize_t i, std::string const& s) {
            PyTuple_SET_ITEM(row.get(), i,
                             history_py_detail::checked(converter<std::string>::to(ctx, s)));
        };
        field(0, member.created_at);
        if (text) {
            field(1, text->id);
            field(2, text->text);
            field(3, text->metadata);
        } else
            field(1, *encoded);
        return row.release();
    }
};
}
