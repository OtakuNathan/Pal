#pragma once
namespace portal {
namespace manager_replay_py = ::pal::native_v1::model::manager_replay;
template <> struct py_backend::converter<manager_replay_py::Strings> {
    static optional<manager_replay_py::Strings> from(context_t& ctx, PyObject* raw) {
        if (!PyTuple_CheckExact(raw))
            return {};
        manager_replay_py::Strings value;
        value.values.reserve(static_cast<std::size_t>(PyTuple_GET_SIZE(raw)));
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(raw); ++i) {
            auto item = converter<std::string>::from(ctx, PyTuple_GET_ITEM(raw, i));
            if (!item)
                return {};
            value.values.push_back(std::move(*item));
        }
        return value;
    }
};
template <> struct py_backend::converter<manager_replay_py::Seeded> {
    static PyObject* to(context_t&, manager_replay_py::Seeded value) {
        return history_py_detail::checked(
            Py_BuildValue("(iO)", static_cast<int>(value.code), value.value ? Py_True : Py_False));
    }
};
template <> struct py_backend::converter<manager_replay_py::Stats> {
    static PyObject* to(context_t&, manager_replay_py::Stats value) {
        return history_py_detail::checked(Py_BuildValue(
            "(iKKK)", static_cast<int>(value.code), static_cast<unsigned long long>(value.requests),
            static_cast<unsigned long long>(value.active),
            static_cast<unsigned long long>(value.proofs)));
    }
};
}
