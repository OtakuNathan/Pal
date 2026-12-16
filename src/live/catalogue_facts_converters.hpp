#pragma once
#include <charconv>
namespace portal {
namespace catalogue_facts_py {
namespace m = ::pal::native_v1::model;
namespace cf = m::catalogue_facts;
using catalog_py_detail::text;
using catalog_py_detail::tuple;
inline std::optional<std::vector<std::string>> list_strings(py_backend::context_t& ctx,
                                                            PyObject* raw) {
    if (!PyList_CheckExact(raw))
        return {};
    std::vector<std::string> values;
    values.reserve(PyList_GET_SIZE(raw));
    for (Py_ssize_t i = 0; i < PyList_GET_SIZE(raw); ++i) {
        auto item = text(ctx, PyList_GET_ITEM(raw, i));
        if (!item)
            return {};
        values.push_back(std::move(*item));
    }
    return values;
}
inline bool decimal(py_backend::context_t& ctx, PyObject* raw, std::optional<std::string>& spelling,
                    std::uint64_t& value, bool saturate) {
    if (raw == Py_None)
        return true;
    if (!PyLong_CheckExact(raw))
        return false;
    py_backend::object_ref encoded(PyObject_Str(raw), py_backend::ref_policy::owned);
    if (!encoded.get())
        return false;
    auto digits = text(ctx, encoded.get());
    if (!digits || digits->empty() || digits->front() < '1' || digits->front() > '9')
        return false;
    auto parsed = std::from_chars(digits->data(), digits->data() + digits->size(), value);
    if (parsed.ptr != digits->data() + digits->size())
        return false;
    if (parsed.ec == std::errc::result_out_of_range && saturate)
        value = std::numeric_limits<std::uint64_t>::max();
    else if (parsed.ec != std::errc{})
        return false;
    spelling.emplace(std::move(*digits));
    return true;
}
inline std::optional<cf::Declaration> declaration(py_backend::context_t& ctx, PyObject* raw,
                                                  PyObject* lower, PyObject* document,
                                                  PyObject* cache, PyObject* direct) {
    if (!PyDict_CheckExact(raw) || !PyBool_Check(direct))
        return {};
    cf::Declaration out;
    auto field = [raw](auto key) { return PyDict_GetItemString(raw, key); };
    auto string = [&](auto key, std::string& dest) {
        auto* value = field(key);
        if (!value)
            return false;
        auto converted = text(ctx, value);
        if (!converted)
            return false;
        dest = std::move(*converted);
        return true;
    };
    if (!string("endpoint_id", out.endpoint) || !string("model_id", out.model) ||
        !string("wire_shape", out.shape) || !string("provider", out.provider) ||
        !string("base_url", out.url) || !string("transport", out.transport) ||
        !string("default_thinking_level", out.default_level))
        return {};
    auto provider_lower = text(ctx, lower), capabilities = text(ctx, document),
         options = text(ctx, cache);
    if (!provider_lower || !capabilities || !options)
        return {};
    out.provider_lower = std::move(*provider_lower);
    out.capabilities_document = std::move(*capabilities);
    auto parsed = ::pal::native_v1::ir::parse_json(*options);
    auto* json = std::get_if<::pal::native_v1::ir::Json>(&parsed);
    if (!json || !json->is_object())
        return {};
    out.cache_options = std::move(*json);
    auto* display = field("display_name");
    auto* context = field("context_window");
    auto* output = field("max_output_tokens");
    auto* priority = field("priority");
    if (!display || !context || !output || !priority || !PyLong_CheckExact(priority))
        return {};
    if (display != Py_None) {
        auto label = text(ctx, display);
        if (!label)
            return {};
        out.display_name.emplace(std::move(*label));
    }
    if (!decimal(ctx, context, out.context_decimal, out.context, false) ||
        !decimal(ctx, output, out.output_decimal, out.output, true))
        return {};
    py_backend::object_ref priority_text(PyObject_Str(priority), py_backend::ref_policy::owned);
    if (!priority_text.get())
        return {};
    auto priority_value = text(ctx, priority_text.get());
    if (!priority_value)
        return {};
    out.priority = std::move(*priority_value);
    auto flag = [&](auto key, bool& dest) {
        auto* value = field(key);
        if (!value || !PyBool_Check(value))
            return false;
        dest = value == Py_True;
        return true;
    };
    if (!flag("supports_vision", out.vision) || !flag("supports_tools", out.tools) ||
        !flag("supports_streaming", out.streaming) || !flag("enabled", out.enabled))
        return {};
    out.direct = direct == Py_True;
    auto read_list = [&](auto key, auto& dest) {
        auto* value = field(key);
        if (!value)
            return false;
        auto items = list_strings(ctx, value);
        if (!items)
            return false;
        dest = std::move(*items);
        return true;
    };
    if (!read_list("input_modalities_blob", out.input_modalities) ||
        !read_list("output_modalities_blob", out.output_modalities) ||
        !read_list("thinking_levels_blob", out.levels))
        return {};
    return out;
}
inline bool identity(py_backend::context_t& ctx, PyObject* raw, cf::Input& out) {
    if (!tuple(raw, 4))
        return false;
    auto digest = text(ctx, PyTuple_GET_ITEM(raw, 0)), origin = text(ctx, PyTuple_GET_ITEM(raw, 1));
    auto* bindings = PyTuple_GET_ITEM(raw, 2);
    auto aliases = catalog_py_detail::strings(ctx, PyTuple_GET_ITEM(raw, 3));
    if (!digest || !origin || !PyTuple_CheckExact(bindings) || !aliases)
        return false;
    out.digest = std::move(*digest);
    out.origin = std::move(*origin);
    out.aliases.insert(aliases->begin(), aliases->end());
    if (out.aliases.size() != aliases->size())
        return false;
    for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(bindings); ++i) {
        auto* row = PyTuple_GET_ITEM(bindings, i);
        if (!tuple(row, 3))
            return false;
        auto shape = text(ctx, PyTuple_GET_ITEM(row, 0)),
             endpoint = text(ctx, PyTuple_GET_ITEM(row, 1)),
             model = text(ctx, PyTuple_GET_ITEM(row, 2));
        if (!shape || !endpoint || !model)
            return false;
        out.ordered.push_back({std::move(*shape), std::move(*endpoint), std::move(*model)});
    }
    return true;
}
inline bool policy(py_backend::context_t& ctx, PyObject* raw, cf::Input& out) {
    if (!tuple(raw, 8))
        return false;
    auto* append = PyTuple_GET_ITEM(raw, 0);
    auto* allowed = PyTuple_GET_ITEM(raw, 1);
    auto* route = PyTuple_GET_ITEM(raw, 2);
    auto mode = text(ctx, PyTuple_GET_ITEM(raw, 3));
    auto history = model_host_py_detail::read_history_admission(PyTuple_GET_ITEM(raw, 4));
    auto* instructions = PyTuple_GET_ITEM(raw, 5);
    auto context = history_py_detail::integer(PyTuple_GET_ITEM(raw, 6));
    auto* recovery = PyTuple_GET_ITEM(raw, 7);
    if (!PyTuple_CheckExact(append) || !tuple(route, 5) || !mode || !history ||
        !tuple(instructions, 5) || !context || *context > 3 || !tuple(recovery, 3) ||
        !PyBool_Check(PyTuple_GET_ITEM(recovery, 0)))
        return false;
    if (allowed != Py_None) {
        auto values = catalog_py_detail::strings(ctx, allowed);
        if (!values)
            return false;
        out.effort_allowed.emplace(std::move(*values));
    }
    for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(append); ++i) {
        auto* edge = PyTuple_GET_ITEM(append, i);
        if (!tuple(edge, 2))
            return false;
        auto key = text(ctx, PyTuple_GET_ITEM(edge, 0));
        auto values = catalog_py_detail::strings(ctx, PyTuple_GET_ITEM(edge, 1));
        if (!key || !values)
            return false;
        out.effort_append.emplace_back(std::move(*key), std::move(*values));
    }
    auto counter = text(ctx, PyTuple_GET_ITEM(route, 0)),
         compact = text(ctx, PyTuple_GET_ITEM(route, 1));
    auto window = history_py_detail::integer(PyTuple_GET_ITEM(route, 2)),
         maximum = history_py_detail::integer(PyTuple_GET_ITEM(route, 3)),
         standard = history_py_detail::integer(PyTuple_GET_ITEM(route, 4));
    auto upper = history_py_detail::integer(PyTuple_GET_ITEM(recovery, 1)),
         attempts = history_py_detail::integer(PyTuple_GET_ITEM(recovery, 2));
    if (!counter || !compact || !window || !maximum || !standard || !upper || !attempts)
        return false;
    out.route = {std::move(*counter), std::move(*compact), *window, *maximum, *standard};
    out.cache_mode = std::move(*mode);
    out.cold.history = *history;
    for (std::size_t i = 0; i < 5; ++i) {
        auto* flag = PyTuple_GET_ITEM(instructions, i);
        if (!PyBool_Check(flag))
            return false;
        out.cold.instructions[i] = flag == Py_True;
    }
    if (*context)
        out.cold.reasoning_context =
            static_cast<::pal::native_v1::ir::ReasoningContext>(*context - 1);
    out.cold.recovery_enabled = PyTuple_GET_ITEM(recovery, 0) == Py_True;
    out.cold.recovery_upper = *upper;
    out.cold.recovery_attempts = *attempts;
    return true;
}
inline PyObject* bindings_to(py_backend::context_t& ctx,
                             std::vector<m::replay::Binding> const& bindings) {
    py_backend::object_ref rows(history_py_detail::checked(PyTuple_New(bindings.size())),
                                py_backend::ref_policy::owned);
    for (std::size_t i = 0; i < bindings.size(); ++i) {
        auto const& b = bindings[i];
        PyTuple_SET_ITEM(rows.get(), i,
                         history_py_detail::checked(Py_BuildValue(
                             "(NNN)", py_backend::converter<std::string>::to(ctx, b.shape),
                             py_backend::converter<std::string>::to(ctx, b.endpoint),
                             py_backend::converter<std::string>::to(ctx, b.model))));
    }
    return rows.release();
}
inline PyObject* row_to(py_backend::context_t& ctx, m::HostEndpointFacts value) {
    auto b = [](bool v) { return v ? Py_True : Py_False; };
    auto n = [](std::uint64_t v) { return static_cast<unsigned long long>(v); };
    auto str = [&](std::string v) {
        return py_backend::converter<std::string>::to(ctx, std::move(v));
    };
    auto strings = [&](std::vector<std::string> const& v) {
        return catalog_py_detail::strings_to(ctx, v);
    };
    auto const& policy = *value.replay_policy;
    auto const& gen = *value.generation_rules;
    auto const& budget = *value.budget_rules;
    auto const& h = *policy.history;
    auto const& recovery = *value.recovery_rules;
    auto const& cache = *value.cache_declaration;
    auto const& public_data = *value.public_declaration;
    py_backend::object_ref row(history_py_detail::checked(PyTuple_New(16)),
                               py_backend::ref_policy::owned);
    auto put = [&](std::size_t i, PyObject* item) {
        PyTuple_SET_ITEM(row.get(), i, history_py_detail::checked(item));
    };
    put(0, str(value.endpoint));
    put(1, str(value.digest));
    put(2, str(value.replay_origin));
    put(3, Py_NewRef(Py_False));
    put(4, Py_NewRef(b(value.supports_effort_updates)));
    put(5, Py_NewRef(b(value.portable_effort_updates)));
    py_backend::object_ref edges(
        history_py_detail::checked(PyTuple_New(value.effort_append.size())),
        py_backend::ref_policy::owned);
    for (std::size_t i = 0; i < value.effort_append.size(); ++i) {
        auto const& edge = value.effort_append[i];
        PyTuple_SET_ITEM(edges.get(), i,
                         history_py_detail::checked(
                             Py_BuildValue("(NN)", str(edge.first), strings(edge.second))));
    }
    put(6, edges.release());
    put(7, strings(value.declared_levels));
    std::vector<std::string> aliases(policy.aliases.begin(), policy.aliases.end());
    put(8, Py_BuildValue("(NNNNNNNO)", str(policy.target.shape), str(policy.target.endpoint),
                         str(policy.target.model), str(policy.origin),
                         bindings_to(ctx, public_data.ordered_bindings), strings(aliases),
                         strings(value.declared_levels), b(policy.updates)));
    put(9, Py_BuildValue("(KiNN)", n(gen.output_limit),
                         gen.default_context ? static_cast<int>(*gen.default_context) + 1 : 0,
                         gen.allowed ? strings(*gen.allowed) : Py_NewRef(Py_None),
                         str(gen.default_level)));
    put(10, Py_BuildValue("(KKKKO)", n(budget.window), n(budget.max_input), n(budget.standard),
                          n(budget.watermark), b(budget.counter)));
    put(11, Py_BuildValue("(OOOOOOOO)", b(h.vision), b(h.scoped), b(h.effort),
                          b(h.unbound_reasoning), b(h.private_recovery), b(h.root_instructions),
                          b(h.manual_budget), b(h.reasoning_context)));
    put(12, Py_NewRef(b(*value.supports_vision)));
    put(13, Py_BuildValue("(OKKK)", b(recovery.enabled), n(recovery.endpoint_default),
                          n(recovery.upper), n(recovery.continuations)));
    put(14, Py_BuildValue("(NNNNN)", str(cache.provider), str(cache.base_url),
                          str(cache.options.dump()), str(cache.reminder->mode),
                          str(cache.reminder->binding)));
    auto const& flags = public_data.instructions;
    put(15, Py_BuildValue("((OOOOO)ONN)", b(flags[0]), b(flags[1]), b(flags[2]), b(flags[3]),
                          b(flags[4]), Py_True, bindings_to(ctx, public_data.ordered_bindings),
                          str(public_data.presentation->dump(-1, ' ', true))));
    return row.release();
}
}
template <> struct py_backend::converter<catalogue_facts_py::cf::Input> {
    using Input = catalogue_facts_py::cf::Input;
    static optional<Input> from(context_t& ctx, PyObject* raw) {
        using namespace catalogue_facts_py;
        if (!tuple(raw, 7))
            return Input{false};
        auto data = declaration(ctx, PyTuple_GET_ITEM(raw, 0), PyTuple_GET_ITEM(raw, 1),
                                PyTuple_GET_ITEM(raw, 2), PyTuple_GET_ITEM(raw, 3),
                                PyTuple_GET_ITEM(raw, 4));
        Input value;
        if (!data || !identity(ctx, PyTuple_GET_ITEM(raw, 5), value) ||
            !policy(ctx, PyTuple_GET_ITEM(raw, 6), value)) {
            if (PyErr_Occurred())
                PyErr_Clear();
            return Input{false};
        }
        value.declaration = std::move(*data);
        return value;
    }
};
template <> struct py_backend::converter<catalogue_facts_py::cf::Receipt> {
    using Receipt = catalogue_facts_py::cf::Receipt;
    static PyObject* to(context_t& ctx, Receipt value) {
        return history_py_detail::checked(
            Py_BuildValue("(iN)", static_cast<int>(value.code),
                          value.facts ? catalogue_facts_py::row_to(ctx, std::move(*value.facts))
                                      : Py_NewRef(Py_None)));
    }
};
}
