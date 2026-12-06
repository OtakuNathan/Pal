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
}
