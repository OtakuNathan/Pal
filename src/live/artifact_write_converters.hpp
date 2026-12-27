#pragma once
namespace portal::image {
template <> struct Codec<artifact_read_py::Mutation> {
    static optional<artifact_read_py::Mutation> from(PyObject* raw) noexcept {
        if (!PyTuple_CheckExact(raw))
            return {};
        artifact_read_py::Mutation value;
        const auto size = PyTuple_GET_SIZE(raw);
        if (size > 19)
            return {};
        value.fields.reserve(static_cast<std::size_t>(size));
        for (Py_ssize_t i = 0; i < size; ++i) {
            auto* item = PyTuple_GetItem(raw, i);
            if (PyUnicode_CheckExact(item)) {
                auto text = Codec<std::string>::from(item);
                if (!text)
                    return {};
                value.fields.emplace_back(std::exchange(*text, {}));
            } else if (PyLong_CheckExact(item)) {
                auto number = PyLong_AsLongLong(item);
                if (number == -1 && PyErr_Occurred())
                    return {};
                value.fields.emplace_back(static_cast<std::int64_t>(number));
            } else
                return {};
        }
        return value;
    }
};
template <> struct Codec<artifact_read_py::WriteReceipt> {
    static Object to(artifact_read_py::WriteReceipt value) noexcept {
        auto rows = artifact_rows({value.code, value.system, std::exchange(value.rows, {})});
        if (!rows)
            return {};
        return receipt(static_cast<int>(value.code), value.system, value.cleanup,
                       static_cast<int>(value.extent), static_cast<long long>(value.count),
                       transfer::move(rows));
    }
};
}
