#pragma once
namespace portal {
namespace role_semantic_py = ::pal::native_v1::model::role_semantic;
template <> struct py_backend::converter<role_semantic_py::Frame> {
    static optional<role_semantic_py::Frame> from(context_t& ctx, PyObject* raw) {
        using namespace role_semantic_py;
        Frame result;
        if (!PyDict_Check(raw))
            return result;
        auto item = [&](char const* key) { return PyDict_GetItemString(raw, key); };
        auto text = [&](char const* key, bool exact = true) -> optional<std::string> {
            auto* field = item(key);
            if (!field || (exact ? !PyUnicode_CheckExact(field) : !PyUnicode_Check(field)))
                return {};
            return converter<std::string>::from(ctx, field);
        };
        auto integer = [&](char const* key) -> optional<std::uint64_t> {
            auto* field = item(key);
            if (!field || !PyLong_CheckExact(field))
                return {};
            auto value = history_py_detail::integer(field);
            if (!value) {
                if (PyErr_Occurred())
                    PyErr_Clear();
                return {};
            }
            return *value;
        };
        auto string_field = [&](char const* key) {
            auto* field = item(key);
            return field && PyUnicode_CheckExact(field);
        };
        auto positive = [&](char const* key) {
            auto* field = item(key);
            if (!field || !PyLong_CheckExact(field))
                return false;
            int overflow = 0;
            auto value = PyLong_AsLongLongAndOverflow(field, &overflow);
            if (PyErr_Occurred()) {
                PyErr_Clear();
                return false;
            }
            return overflow > 0 || (overflow == 0 && value > 0);
        };
        auto exact = [&](std::initializer_list<char const*> keys) {
            if (PyDict_Size(raw) != static_cast<Py_ssize_t>(keys.size()))
                return false;
            for (auto key : keys)
                if (!item(key))
                    return false;
            return true;
        };
        auto event = text("event", false);
        if (!event)
            return result;
        if (*event == "semantic_retry") {
            result.kind = Kind::retry;
            auto id = text("attempt_id");
            auto index = integer("index"), delay = integer("delay_ms"),
                 reason = integer("reason_code");
            if (id && index && delay && reason &&
                exact({"event", "attempt_id", "index", "delay_ms", "reason_code", "usage"})) {
                result.valid = true;
                result.identity = std::move(*id);
                result.number = *index;
                result.delay = *delay;
                result.reason = *reason;
            }
        } else if (*event == "provider_started") {
            result.kind = Kind::accept;
            if (!item("attempt_id"))
                result.valid = true;
            else if (auto id = text("attempt_id", false); id && !id->empty()) {
                result.valid = true;
                result.identity = std::move(*id);
            }
        } else if (*event == "semantic_preflight") {
            result.kind = Kind::advice;
            result.valid =
                exact({"event", "target_input_budget", "reserved_output_tokens", "response"}) &&
                positive("target_input_budget") && positive("reserved_output_tokens") &&
                PyDict_Check(item("response"));
        } else if (*event == "semantic_attempt") {
            result.kind = Kind::attempt;
            auto identity = text("attempt_id"), status = text("status");
            if (identity && status && (*status == "success" || *status == "failed") &&
                exact({"event", "attempt_id", "status", "usage", "provider_generation_id",
                       "returned_model", "actual_provider", "service_tier", "error_type"}) &&
                string_field("provider_generation_id") && string_field("returned_model") &&
                string_field("actual_provider") && string_field("service_tier") &&
                string_field("error_type")) {
                result.valid = true;
                result.identity = std::move(*identity);
            }
        } else if (*event == "semantic_update") {
            auto delta = text("delta_kind", false);
            result.kind = delta && *delta == "state" ? Kind::terminal : Kind::update;
            auto sequence = integer("sequence");
            auto* response = item("response");
            if (delta && sequence) {
                result.valid = true;
                result.number = *sequence;
                result.response_valid = response && PyDict_Check(response);
            }
        }
        return result;
    }
};
template <> struct py_backend::converter<role_semantic_py::Identities> {
    static optional<role_semantic_py::Identities> from(context_t& ctx, PyObject* raw) {
        if (!PyTuple_CheckExact(raw))
            return {};
        role_semantic_py::Identities value;
        value.values.reserve(static_cast<std::size_t>(PyTuple_GET_SIZE(raw)));
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(raw); ++i) {
            auto id = converter<std::string>::from(ctx, PyTuple_GET_ITEM(raw, i));
            if (!id)
                return {};
            value.values.push_back(std::move(*id));
        }
        return value;
    }
};
template <> struct py_backend::converter<role_semantic_py::Receipt> {
    static PyObject* to(context_t& ctx, role_semantic_py::Receipt value) {
        return history_py_detail::checked(Py_BuildValue(
            "(iNN)", static_cast<int>(value.code),
            history_py_detail::checked(converter<std::string>::to(ctx, std::move(value.identity))),
            PyBool_FromLong(value.explicit_attempts)));
    }
};
}
