#pragma once
namespace portal {
template <> struct py_backend::converter<::pal::native_v1::history::role_checkpoint_replay::Query> {
    using Query = ::pal::native_v1::history::role_checkpoint_replay::Query;
    static optional<Query> from(context_t& ctx, PyObject* raw) {
        if (!PyTuple_CheckExact(raw) || PyTuple_GET_SIZE(raw) != 7 ||
            !PyLong_CheckExact(PyTuple_GET_ITEM(raw, 6)))
            return {};
        std::array<std::string, 6> texts;
        for (Py_ssize_t i = 0; i < 6; ++i) {
            auto value = converter<std::string>::from(ctx, PyTuple_GET_ITEM(raw, i));
            if (!value)
                return {};
            texts[static_cast<std::size_t>(i)] = std::move(*value);
        }
        auto fence = history_py_detail::integer(PyTuple_GET_ITEM(raw, 6));
        if (!fence)
            return {};
        return Query{std::move(texts[0]),
                     std::move(texts[1]),
                     std::move(texts[2]),
                     std::move(texts[3]),
                     std::move(texts[4]),
                     std::move(texts[5]),
                     *fence};
    }
};
template <>
struct py_backend::converter<::pal::native_v1::history::role_checkpoint_replay::Receipt> {
    using Receipt = ::pal::native_v1::history::role_checkpoint_replay::Receipt;
    static PyObject* to(context_t&, Receipt value) {
        ::pal::native_v1::security::fernet::Cleansed turns(std::move(value.turns));
        auto* raw = PyUnicode_DecodeUTF8(turns.value.data(),
                                         static_cast<Py_ssize_t>(turns.value.size()), "strict");
        if (!raw)
            return history_py_detail::checked(raw);
        return history_py_detail::checked(Py_BuildValue(
            "(iiiiiN)", static_cast<int>(value.code), static_cast<int>(value.file_code),
            static_cast<int>(value.stage), value.system, static_cast<int>(value.auth_code), raw));
    }
};
}
