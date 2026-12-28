#pragma once
namespace portal {
namespace role_semantic_aux_py = ::pal::native_v1::model::role_semantic_aux;
template <> struct py_backend::converter<role_semantic_aux_py::Frame> {
    static optional<role_semantic_aux_py::Frame> from(context_t& ctx, PyObject* raw) {
        using namespace role_semantic_aux_py;
        Frame result;
        if (!PyDict_Check(raw))
            return result;
        auto item = [](PyObject* object, char const* key) {
            return PyDict_GetItemString(object, key);
        };
        auto text = [&](PyObject* object, char const* key) -> optional<std::string> {
            auto* field = item(object, key);
            if (!field || !PyUnicode_Check(field))
                return {};
            return converter<std::string>::from(ctx, field);
        };
        auto mapping = [](PyObject* value) { return value && PyDict_Check(value); };
        auto list = [](PyObject* value) { return value && PyList_Check(value); };
        auto integer = [](PyObject* value, bool positive) {
            if (!value || !PyLong_CheckExact(value))
                return false;
            int overflow = 0;
            auto number = PyLong_AsLongLongAndOverflow(value, &overflow);
            if (PyErr_Occurred()) {
                PyErr_Clear();
                return false;
            }
            return overflow > 0 || (overflow == 0 && (positive ? number > 0 : number >= 0));
        };
        auto exact = [&](PyObject* object, std::initializer_list<char const*> keys) {
            if (!mapping(object) || PyDict_Size(object) != static_cast<Py_ssize_t>(keys.size()))
                return false;
            for (auto key : keys)
                if (!item(object, key))
                    return false;
            return true;
        };
        auto event = text(raw, "event");
        if (!event)
            return result;
        if (*event == "provider_started") {
            result.kind = Kind::started;
            result.valid = true;
        } else if (*event == "semantic_count") {
            result.kind = Kind::count;
            result.valid = integer(item(raw, "input_tokens"), false);
        } else if (*event == "semantic_preflight_advice") {
            result.kind = Kind::preflight;
            auto* advice = item(raw, "advice");
            if (!exact(raw, {"event", "advice"}) ||
                !exact(advice, {"status", "active_model", "fallback_chain", "target_input_budget",
                                "reserved_output_tokens", "breakdown"}))
                return result;
            auto status = text(advice, "status"), model = text(advice, "active_model");
            auto* fallback = item(advice, "fallback_chain");
            auto* breakdown = item(advice, "breakdown");
            if (!status || (*status != "ready" && *status != "compact_required") || !model ||
                !list(fallback) || PyList_GET_SIZE(fallback) != 0 ||
                !integer(item(advice, "target_input_budget"), false) ||
                !integer(item(advice, "reserved_output_tokens"), true) || !mapping(breakdown))
                return result;
            PyObject* key = nullptr;
            PyObject* value = nullptr;
            Py_ssize_t position = 0;
            while (PyDict_Next(breakdown, &position, &key, &value))
                if (value != Py_None && !PyUnicode_CheckExact(value) && !PyLong_CheckExact(value) &&
                    !PyBool_Check(value))
                    return result;
            result.valid = true;
            result.model = std::move(*model);
        } else if (*event == "semantic_compact") {
            result.kind = Kind::compact;
            auto* output = item(raw, "output");
            if (!list(output) || !mapping(item(raw, "usage")) || !mapping(item(raw, "diagnostics")))
                return result;
            for (Py_ssize_t i = 0; i < PyList_GET_SIZE(output); ++i)
                if (!mapping(PyList_GET_ITEM(output, i)))
                    return result;
            result.valid = true;
        } else if (*event == "semantic_compact_transaction") {
            result.kind = Kind::transaction;
            auto* replay = item(raw, "replay");
            if (!mapping(replay) || !integer(item(raw, "input_tokens"), false) ||
                !mapping(item(raw, "usage")))
                return result;
            auto endpoint = text(replay, "endpoint_id"), model = text(replay, "model_id"),
                 shape = text(replay, "wire_shape");
            auto* source = item(replay, "source_payload");
            if (!endpoint || !model || !shape || !mapping(item(replay, "payload")) ||
                (source && source != Py_None && !mapping(source)))
                return result;
            result.valid = true;
            result.endpoint = std::move(*endpoint);
            result.model = std::move(*model);
            result.shape = std::move(*shape);
        }
        return result;
    }
};
template <> struct py_backend::converter<role_semantic_aux_py::Receipt> {
    static PyObject* to(context_t&, role_semantic_aux_py::Receipt value) {
        return history_py_detail::checked(
            Py_BuildValue("(iN)", static_cast<int>(value.code), PyBool_FromLong(value.received)));
    }
};
}
