#pragma once
namespace portal {
template <> struct py_backend::converter<::pal::native_v1::persistence::PackedValue> {
    static optional<::pal::native_v1::persistence::PackedValue> from(context_t&, PyObject* value) {
        if (!PyBytes_CheckExact(value))
            return {};
        auto size = PyBytes_GET_SIZE(value);
        if (size < 0 ||
            static_cast<std::uint64_t>(size) > ::pal::native_v1::persistence::max_record)
            return {};
        auto* data = reinterpret_cast<unsigned char const*>(PyBytes_AS_STRING(value));
        return ::pal::native_v1::persistence::PackedValue{{data, data + size}};
    }
    static PyObject* to(context_t&, ::pal::native_v1::persistence::PackedValue const& value) {
        return PyBytes_FromStringAndSize(reinterpret_cast<char const*>(value.bytes.data()),
                                         value.bytes.size());
    }
};
template <> struct py_backend::converter<::pal::native_v1::persistence::HistoryShellValue> {
    using Value = ::pal::native_v1::persistence::HistoryShellValue;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        using namespace ::pal::native_v1::persistence;
        if (PyBytes_CheckExact(raw)) {
            auto legacy = converter<PackedValue>::from(ctx, raw);
            if (!legacy)
                return {};
            return Value(std::move(*legacy));
        }
        if (!PyTuple_CheckExact(raw) || PyTuple_GET_SIZE(raw) != 7)
            return {};
        auto text = [&](Py_ssize_t i) -> optional<std::string> {
            auto* field = PyTuple_GET_ITEM(raw, i);
            return PyUnicode_CheckExact(field) ? converter<std::string>::from(ctx, field)
                                               : optional<std::string>{};
        };
        auto logical = text(0), workflow = text(1), stage = text(2), spec = text(5);
        auto sequence = history_py_detail::integer(PyTuple_GET_ITEM(raw, 3));
        auto fence = history_py_detail::integer(PyTuple_GET_ITEM(raw, 4));
        auto* modules = PyTuple_GET_ITEM(raw, 6);
        if (!logical || !workflow || !stage || !spec || !sequence || !fence ||
            !PyTuple_CheckExact(modules) ||
            static_cast<std::size_t>(PyTuple_GET_SIZE(modules)) > max_nodes)
            return {};
        SnapshotShellQuery out{{std::move(*logical), std::move(*workflow), std::move(*stage),
                                *sequence, *fence, std::move(*spec)},
                               {}};
        out.modules.reserve(PyTuple_GET_SIZE(modules));
        std::size_t total = 0;
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(modules); ++i) {
            auto* record = PyTuple_GET_ITEM(modules, i);
            if (!PyTuple_CheckExact(record) || PyTuple_GET_SIZE(record) != 3)
                return {};
            if (!PyUnicode_CheckExact(PyTuple_GET_ITEM(record, 0)) ||
                !PyUnicode_CheckExact(PyTuple_GET_ITEM(record, 1)))
                return {};
            auto id = converter<std::string>::from(ctx, PyTuple_GET_ITEM(record, 0));
            auto schema = converter<std::string>::from(ctx, PyTuple_GET_ITEM(record, 1));
            auto* packed = PyTuple_GET_ITEM(record, 2);
            if (!id || !schema || !PyBytes_CheckExact(packed) ||
                static_cast<std::size_t>(PyBytes_GET_SIZE(packed)) > max_record - total)
                return {};
            auto payload = converter<PackedValue>::from(ctx, packed);
            if (!payload)
                return {};
            total += payload->bytes.size();
            out.modules.push_back({std::move(*id), std::move(*schema), std::move(*payload)});
        }
        return Value(std::move(out));
    }
};
namespace checkpoint_payload_py_detail {
using Packed = ::pal::native_v1::persistence::PackedValue;
inline constexpr char name[] = "pal.native.checkpoint_payload.v1";
inline void destroy(PyObject* capsule) noexcept {
    auto* value = static_cast<Packed*>(PyCapsule_GetPointer(capsule, name));
    if (value)
        delete value;
    else
        PyErr_Clear();
}
inline PyObject* hold(Packed value) {
    auto owned = std::make_unique<Packed>(std::move(value));
    auto* capsule = PyCapsule_New(owned.get(), name, destroy);
    if (capsule)
        (void)owned.release();
    return capsule;
}
}
template <> struct py_backend::converter<::pal::native_v1::persistence::HistoryPackedValue> {
    using Value = ::pal::native_v1::persistence::HistoryPackedValue;
    static optional<Value> from(context_t& ctx, PyObject* value) {
        if (PyCapsule_IsValid(value, checkpoint_payload_py_detail::name)) {
            auto* packed = static_cast<checkpoint_payload_py_detail::Packed const*>(
                PyCapsule_GetPointer(value, checkpoint_payload_py_detail::name));
            if (!packed || packed->bytes.size() > ::pal::native_v1::persistence::max_record)
                return {};
            // The capsule remains immutable for retry and explicit cold reads.
            // Only this owning native command crosses into the storage lane.
            return Value{*packed};
        }
        auto bytes = converter<::pal::native_v1::persistence::PackedValue>::from(ctx, value);
        if (!bytes)
            return {};
        return Value{std::move(*bytes)};
    }
};
template <> struct py_backend::converter<::pal::native_v1::persistence::Reply> {
    static PyObject* to(context_t&, ::pal::native_v1::persistence::Reply const& r) {
        auto* spec =
            PyUnicode_FromStringAndSize(r.runtime_spec_hash.data(), r.runtime_spec_hash.size());
        if (!spec)
            return nullptr;
        auto* bytes = PyBytes_FromStringAndSize(reinterpret_cast<char const*>(r.snapshot.data()),
                                                r.snapshot.size());
        if (!bytes) {
            Py_DECREF(spec);
            return nullptr;
        }
        return history_py_detail::checked(
            Py_BuildValue("(iiiiKKNON)", static_cast<int>(r.failure.code), r.failure.system,
                          static_cast<int>(r.failure.extent), r.failure.cleanup,
                          static_cast<unsigned long long>(r.sequence),
                          static_cast<unsigned long long>(r.last_bytes), spec,
                          r.changed ? Py_True : Py_False, bytes));
    }
};
template <> struct py_backend::converter<::pal::native_v1::persistence::JournalNumber> {
    static optional<::pal::native_v1::persistence::JournalNumber> from(context_t&,
                                                                       PyObject* value) {
        auto number = history_py_detail::integer(value);
        if (!number)
            return {};
        return ::pal::native_v1::persistence::JournalNumber{*number};
    }
};
template <> struct py_backend::converter<::pal::native_v1::persistence::Admission> {
    static PyObject* to(context_t&, ::pal::native_v1::persistence::Admission const& value) {
        return history_py_detail::checked(
            Py_BuildValue("(iiK)", static_cast<int>(value.failure.code), value.failure.system,
                          static_cast<unsigned long long>(value.ticket.value)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::persistence::Taken> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::persistence::Taken const& value) {
        return history_py_detail::checked(
            Py_BuildValue("(iiON)", static_cast<int>(value.transport.code), value.transport.system,
                          value.ready ? Py_True : Py_False,
                          converter<::pal::native_v1::persistence::Reply>::to(ctx, value.reply)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::persistence::ArchiveTaken> {
    using Value = ::pal::native_v1::persistence::ArchiveTaken;
    static PyObject* to(context_t& ctx, Value value) {
        return history_py_detail::checked(Py_BuildValue(
            "(iiON)", static_cast<int>(value.transport.code), value.transport.system,
            value.ready ? Py_True : Py_False,
            history_py_detail::checked(Py_BuildValue(
                "(iN)", static_cast<int>(value.reply.index()),
                std::visit(
                    [&](auto item) -> PyObject* {
                        using T = std::decay_t<decltype(item)>;
                        if constexpr (std::is_same_v<
                                          T, ::pal::native_v1::persistence::BoundArchiveReceipt> ||
                                      std::is_same_v<
                                          T, ::pal::native_v1::persistence::ResetStorageReceipt>) {
                            // No legacy facade method submits the bound native operation.
                            PyErr_SetString(
                                PyExc_RuntimeError,
                                "native checkpoint storage receipt has no legacy converter");
                            return nullptr;
                        } else
                            return converter<T>::to(ctx, std::move(item));
                    },
                    std::move(value.reply))))));
    }
};
}
