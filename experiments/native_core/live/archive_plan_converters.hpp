#pragma once
namespace portal {
template <> struct py_backend::converter<::pal::native_v1::persistence::archive::AdmissionQuery> {
    using Value = ::pal::native_v1::persistence::archive::AdmissionQuery;
    static optional<Value> from(context_t& ctx, PyObject* value) {
        using namespace ::pal::native_v1::persistence::archive;
        if (!catalog_py_detail::tuple(value, 2))
            return {};
        auto filename = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(value, 0));
        if (!filename)
            return {};
        Value out;
        out.filename = std::move(*filename);
        auto* batch = PyTuple_GET_ITEM(value, 1);
        // Only JSON object/string/array shape facts at this edge. No borrowed
        // PyObject is retained across the unlocked native call.
        if (!PyDict_CheckExact(batch))
            return out;
        auto text_value = [](PyObject* raw) -> std::optional<std::string> {
            if (!raw || !PyUnicode_CheckExact(raw))
                return {};
            Py_ssize_t size{};
            auto* data = PyUnicode_AsUTF8AndSize(raw, &size);
            if (!data) {
                PyErr_Clear();
                return {};
            }
            return std::string(data, static_cast<std::size_t>(size));
        };
        auto field = [&](PyObject* object, char const* key) {
            return text_value(PyDict_GetItemString(object, key));
        };
        out.kind = field(batch, "kind");
        out.state = field(batch, "state");
        out.operation = field(batch, "operation_id");
        out.source = field(batch, "source_incarnation");
        out.target = field(batch, "target_incarnation");
        out.timezone = field(batch, "timezone");
        auto* rows = PyDict_GetItemString(batch, "records");
        if (!rows || !PyList_CheckExact(rows))
            return out;
        out.rows.emplace();
        out.rows->reserve(PyList_GET_SIZE(rows));
        // Reuse the three field names throughout the row array instead of
        // allocating a Python Unicode key for every dictionary lookup.
        py_backend::object_ref type_key(PyUnicode_FromString("type"),
                                        py_backend::ref_policy::owned);
        py_backend::object_ref id_key(PyUnicode_FromString("message_id"),
                                      py_backend::ref_policy::owned);
        py_backend::object_ref source_key(PyUnicode_FromString("conversation_id"),
                                          py_backend::ref_policy::owned);
        if (!type_key.get() || !id_key.get() || !source_key.get())
            return {};
        auto row_field = [&](PyObject* row, PyObject* key) {
            auto* raw = PyDict_GetItemWithError(row, key);
            if (!raw && PyErr_Occurred())
                PyErr_Clear();
            return text_value(raw);
        };
        for (Py_ssize_t i = 0; i < PyList_GET_SIZE(rows); ++i) {
            auto* row = PyList_GET_ITEM(rows, i);
            if (!PyDict_CheckExact(row)) {
                out.rows->emplace_back();
                continue;
            }
            out.rows->push_back({row_field(row, type_key.get()), row_field(row, id_key.get()),
                                 row_field(row, source_key.get())});
        }
        return out;
    }
};
template <> struct py_backend::converter<::pal::native_v1::persistence::archive::AdmissionReceipt> {
    static PyObject* to(context_t& ctx,
                        ::pal::native_v1::persistence::archive::AdmissionReceipt value) {
        using namespace ::pal::native_v1::persistence::archive;
        using Text = converter<std::string>;
        if (!value.batch)
            return Py_BuildValue("(iO)", static_cast<int>(value.code), Py_None);
        auto batch = std::move(*value.batch);
        auto* target = batch.target ? Text::to(ctx, std::move(*batch.target)) : Py_NewRef(Py_None);
        auto* body = Py_BuildValue("(ssNNNN)", batch.kind == Kind::compact ? "compact" : "reset",
                                   batch.state == State::prepared ? "prepared" : "committed",
                                   Text::to(ctx, std::move(batch.operation_id)),
                                   Text::to(ctx, std::move(batch.source)), target,
                                   catalog_py_detail::strings_to(ctx, batch.message_ids));
        if (!body)
            return nullptr;
        return Py_BuildValue("(iN)", static_cast<int>(value.code), body);
    }
};
namespace archive_py_detail {
template <class Value> optional<Value> common(py_backend::context_t& ctx, PyObject* value) {
    using catalog_py_detail::tuple;
    using catalog_py_detail::text;
    using catalog_py_detail::strings;
    if (!tuple(value, 4))
        return {};
    auto incarnation = text(ctx, PyTuple_GET_ITEM(value, 0));
    auto* live = PyTuple_GET_ITEM(value, 1);
    auto compact = strings(ctx, PyTuple_GET_ITEM(value, 2));
    auto* batches = PyTuple_GET_ITEM(value, 3);
    if (!incarnation || !compact || !PyTuple_CheckExact(live) || !PyTuple_CheckExact(batches))
        return {};
    Value out{std::move(*incarnation), {}, std::move(*compact), {}};
    out.live.reserve(PyTuple_GET_SIZE(live));
    for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(live); ++i) {
        auto* item = PyTuple_GET_ITEM(live, i);
        if (!tuple(item, 2))
            return {};
        auto source = text(ctx, PyTuple_GET_ITEM(item, 0)),
             id = text(ctx, PyTuple_GET_ITEM(item, 1));
        if (!source || !id)
            return {};
        out.live.emplace_back(std::move(*source), std::move(*id));
    }
    out.batches.reserve(PyTuple_GET_SIZE(batches));
    return out;
}
}
template <> struct py_backend::converter<::pal::native_v1::persistence::archive::Query> {
    using Value = ::pal::native_v1::persistence::archive::Query;
    static optional<Value> from(context_t& ctx, PyObject* value) {
        using namespace ::pal::native_v1::persistence::archive;
        using catalog_py_detail::tuple;
        using catalog_py_detail::text;
        using catalog_py_detail::strings;
        auto common = archive_py_detail::common<Value>(ctx, value);
        if (!common)
            return {};
        auto out = std::move(*common);
        auto* batches = PyTuple_GET_ITEM(value, 3);
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(batches); ++i) {
            auto* item = PyTuple_GET_ITEM(batches, i);
            if (!tuple(item, 6))
                return {};
            auto kind = text(ctx, PyTuple_GET_ITEM(item, 0)),
                 state = text(ctx, PyTuple_GET_ITEM(item, 1));
            auto operation = text(ctx, PyTuple_GET_ITEM(item, 2)),
                 source = text(ctx, PyTuple_GET_ITEM(item, 3));
            auto* target = PyTuple_GET_ITEM(item, 4);
            auto ids = strings(ctx, PyTuple_GET_ITEM(item, 5));
            if (!kind || (*kind != "compact" && *kind != "reset") || !state ||
                (*state != "prepared" && *state != "committed") || !operation || !source || !ids)
                return {};
            std::optional<std::string> target_id;
            if (target != Py_None) {
                auto parsed = text(ctx, target);
                if (!parsed)
                    return {};
                target_id = std::move(*parsed);
            }
            out.batches.push_back({*kind == "compact" ? Kind::compact : Kind::reset,
                                   *state == "prepared" ? State::prepared : State::committed,
                                   std::move(*operation), std::move(*source), std::move(target_id),
                                   std::move(*ids)});
        }
        return out;
    }
};
template <>
struct py_backend::converter<::pal::native_v1::persistence::archive::AuthenticatedQuery> {
    using Value = ::pal::native_v1::persistence::archive::AuthenticatedQuery;
    static optional<Value> from(context_t& ctx, PyObject* value) {
        auto common = archive_py_detail::common<Value>(ctx, value);
        if (!common)
            return {};
        auto out = std::move(*common);
        auto* batches = PyTuple_GET_ITEM(value, 3);
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(batches); ++i) {
            auto item = converter<::pal::native_v1::persistence::archive::AdmissionQuery>::from(
                ctx, PyTuple_GET_ITEM(batches, i));
            if (!item)
                return {};
            out.batches.push_back(std::move(*item));
        }
        return out;
    }
};
template <> struct py_backend::converter<::pal::native_v1::persistence::archive::Receipt> {
    static PyObject* to(context_t&, ::pal::native_v1::persistence::archive::Receipt value) {
        auto* rows = PyTuple_New(value.decisions.size());
        if (!rows)
            return nullptr;
        Py_ssize_t i = 0;
        for (auto decision : value.decisions) {
            auto* row = Py_BuildValue("(Ki)", static_cast<unsigned long long>(decision.index),
                                      static_cast<int>(decision.disposition));
            if (!row) {
                Py_DECREF(rows);
                return nullptr;
            }
            PyTuple_SET_ITEM(rows, i++, row);
        }
        return Py_BuildValue("(iN)", static_cast<int>(value.code), rows);
    }
};
}
