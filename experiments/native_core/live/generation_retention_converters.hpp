#pragma once
namespace portal {
template <> struct py_backend::converter<::pal::native_v1::memory::retention::Cutoff> {
    using Value = ::pal::native_v1::memory::retention::Cutoff;
    static optional<Value> from(context_t&, PyObject* raw) {
        if (!PyLong_CheckExact(raw))
            return {};
        auto value = PyLong_AsLongLong(raw);
        if (PyErr_Occurred()) {
            PyErr_Clear();
            return {};
        }
        return Value{value};
    }
};
template <> struct py_backend::converter<::pal::native_v1::memory::retention::PinReceipt> {
    using Value = ::pal::native_v1::memory::retention::PinReceipt;
    static PyObject* to(context_t& ctx, Value value) {
        return history_py_detail::checked(
            Py_BuildValue("(iiiiiN)", static_cast<int>(value.stage), value.system, value.sqlite,
                          value.cleanup, static_cast<int>(value.extent),
                          converter<std::string>::to(ctx, std::move(value.generation))));
    }
};
template <> struct py_backend::converter<::pal::native_v1::memory::retention::RoleBindingReceipt> {
    using Value = ::pal::native_v1::memory::retention::RoleBindingReceipt;
    static PyObject* to(context_t& ctx, Value value) {
        return history_py_detail::checked(
            Py_BuildValue("(iiiiiNN)", static_cast<int>(value.stage), value.system, value.sqlite,
                          value.cleanup, static_cast<int>(value.extent),
                          converter<std::string>::to(ctx, std::move(value.generation)),
                          converter<std::string>::to(ctx, std::move(value.provider))));
    }
};
template <> struct py_backend::converter<::pal::native_v1::memory::retention::CollectReceipt> {
    using Value = ::pal::native_v1::memory::retention::CollectReceipt;
    static PyObject* to(context_t& ctx, Value value) {
        auto tuple = [&](std::vector<std::string> ids) {
            py_backend::object_ref result(history_py_detail::checked(PyTuple_New(ids.size())),
                                          py_backend::ref_policy::owned);
            for (std::size_t i = 0; i < ids.size(); ++i)
                PyTuple_SET_ITEM(
                    result.get(), i,
                    history_py_detail::checked(converter<std::string>::to(ctx, std::move(ids[i]))));
            return result.release();
        };
        return history_py_detail::checked(
            Py_BuildValue("(iiiiiNNN)", static_cast<int>(value.stage), value.system, value.sqlite,
                          value.cleanup, static_cast<int>(value.extent),
                          tuple(std::move(value.collected)), tuple(std::move(value.removed)),
                          converter<std::string>::to(ctx, std::move(value.partial))));
    }
};
}
