#pragma once
namespace portal {
template <> struct py_backend::converter<::pal::native_v1::execution::GateConfiguration> {
    static optional<::pal::native_v1::execution::GateConfiguration> from(context_t&,
                                                                         PyObject* value) {
        using ::pal::native_v1::execution::GateConfiguration;
        auto parse = [](PyObject* object) -> optional<unsigned> {
            auto number = history_py_detail::integer(object);
            if (!number || *number > std::numeric_limits<unsigned>::max())
                return {};
            return optional<unsigned>(static_cast<unsigned>(*number));
        };
        if (PyTuple_CheckExact(value) && PyTuple_GET_SIZE(value) == 2) {
            auto capacity = parse(PyTuple_GET_ITEM(value, 0));
            auto workers = parse(PyTuple_GET_ITEM(value, 1));
            if (!capacity || !workers)
                return {};
            return optional<GateConfiguration>({*capacity, *workers});
        }
        auto capacity = parse(value);
        if (!capacity)
            return {};
        return optional<GateConfiguration>({*capacity, 0});
    }
};
template <> struct py_backend::converter<::pal::native_v1::execution::GateTicketNumber> {
    static optional<::pal::native_v1::execution::GateTicketNumber> from(context_t&,
                                                                        PyObject* value) {
        auto number = history_py_detail::integer(value);
        if (!number)
            return {};
        return optional<::pal::native_v1::execution::GateTicketNumber>({*number});
    }
};
template <> struct py_backend::converter<::pal::native_v1::execution::GateSubmission> {
    static PyObject* to(context_t&, ::pal::native_v1::execution::GateSubmission const& r) {
        return history_py_detail::checked(Py_BuildValue(
            "(iK)", static_cast<int>(r.code), static_cast<unsigned long long>(r.ticket.value)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::execution::GateSnapshot> {
    static PyObject* to(context_t&, ::pal::native_v1::execution::GateSnapshot const& r) {
        return history_py_detail::checked(Py_BuildValue(
            "(iKOKKK)", static_cast<int>(r.code), static_cast<unsigned long long>(r.readers),
            r.writer ? Py_True : Py_False, static_cast<unsigned long long>(r.waiting_readers),
            static_cast<unsigned long long>(r.waiting_writers),
            static_cast<unsigned long long>(r.lost_receivers)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::execution::MountNumber> {
    static optional<::pal::native_v1::execution::MountNumber> from(context_t&, PyObject* value) {
        auto number = history_py_detail::integer(value);
        if (!number)
            return {};
        return optional<::pal::native_v1::execution::MountNumber>({*number});
    }
};
template <> struct py_backend::converter<::pal::native_v1::execution::RegistryUpdate> {
    static optional<::pal::native_v1::execution::RegistryUpdate> from(context_t&, PyObject* value) {
        if (!PyTuple_CheckExact(value) || PyTuple_GET_SIZE(value) != 3)
            return {};
        auto expected = history_py_detail::integer(PyTuple_GET_ITEM(value, 0));
        auto candidate = history_py_detail::integer(PyTuple_GET_ITEM(value, 1));
        auto* mounts = PyTuple_GET_ITEM(value, 2);
        if (!expected || !candidate || !PyTuple_CheckExact(mounts))
            return {};
        ::pal::native_v1::execution::RegistryUpdate result{*expected, *candidate, {}};
        result.mounts.reserve(PyTuple_GET_SIZE(mounts));
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(mounts); ++i) {
            auto token = history_py_detail::integer(PyTuple_GET_ITEM(mounts, i));
            if (!token)
                return {};
            result.mounts.push_back({*token});
        }
        return optional<::pal::native_v1::execution::RegistryUpdate>(std::move(result));
    }
};
template <> struct py_backend::converter<::pal::native_v1::execution::MountReceipt> {
    static PyObject* to(context_t&, ::pal::native_v1::execution::MountReceipt const& r) {
        return history_py_detail::checked(Py_BuildValue(
            "(iK)", static_cast<int>(r.code), static_cast<unsigned long long>(r.mount.value)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::execution::RegistryReceipt> {
    static PyObject* to(context_t&, ::pal::native_v1::execution::RegistryReceipt const& r) {
        return history_py_detail::checked(Py_BuildValue(
            "(iK)", static_cast<int>(r.code), static_cast<unsigned long long>(r.generation)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::execution::WorkerNumber> {
    static optional<::pal::native_v1::execution::WorkerNumber> from(context_t&, PyObject* value) {
        auto number = history_py_detail::integer(value);
        if (!number)
            return {};
        return optional<::pal::native_v1::execution::WorkerNumber>({*number});
    }
};
template <> struct py_backend::converter<::pal::native_v1::execution::WorkerObservation> {
    static optional<::pal::native_v1::execution::WorkerObservation> from(context_t&,
                                                                         PyObject* value) {
        auto number = history_py_detail::integer(value);
        if (!number || *number < 1 || *number > 6)
            return {};
        return optional<::pal::native_v1::execution::WorkerObservation>(
            static_cast<::pal::native_v1::execution::WorkerObservation>(*number));
    }
};
template <> struct py_backend::converter<::pal::native_v1::execution::WorkerOffer> {
    static PyObject* to(context_t&, ::pal::native_v1::execution::WorkerOffer const& r) {
        return history_py_detail::checked(Py_BuildValue(
            "(iK)", static_cast<int>(r.code), static_cast<unsigned long long>(r.worker.value)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::execution::WorkerSettlement> {
    static PyObject* to(context_t&, ::pal::native_v1::execution::WorkerSettlement const& r) {
        return history_py_detail::checked(Py_BuildValue("(iiO)", static_cast<int>(r.code),
                                                        static_cast<int>(r.observation),
                                                        r.cancelled ? Py_True : Py_False));
    }
};
}
