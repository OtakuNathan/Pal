#pragma once
namespace portal {
template <> struct py_backend::converter<::pal::native_v1::persistence::memory_metadata::Query> {
    using Value = ::pal::native_v1::persistence::memory_metadata::Query;
    static optional<Value> from(context_t&, PyObject* value) {
        if (!PyBytes_CheckExact(value))
            return {};
        auto size = PyBytes_GET_SIZE(value);
        if (size < 0 ||
            static_cast<std::uint64_t>(size) > ::pal::native_v1::persistence::max_record)
            return {};
        auto* data = reinterpret_cast<unsigned char const*>(PyBytes_AS_STRING(value));
        return Value{{data, data + size}};
    }
};
template <> struct py_backend::converter<::pal::native_v1::persistence::memory_metadata::Receipt> {
    static PyObject* to(context_t& ctx,
                        ::pal::native_v1::persistence::memory_metadata::Receipt value) {
        using catalog_py_detail::strings_to;
        using Text = converter<std::string>;
        auto* records = PyTuple_New(value.receipts.size());
        if (!records)
            return nullptr;
        Py_ssize_t i = 0;
        for (auto& record : value.receipts) {
            auto* row = history_py_detail::checked(
                Py_BuildValue("(NNKKNNNKNNNN)", Text::to(ctx, std::move(record.op_id)),
                              Text::to(ctx, std::move(record.status)),
                              static_cast<unsigned long long>(record.epoch_before),
                              static_cast<unsigned long long>(record.epoch_after),
                              Text::to(ctx, std::move(record.summary_source_id)),
                              Text::to(ctx, std::move(record.source_stamp)),
                              Text::to(ctx, std::move(record.successor_turn_id)),
                              static_cast<unsigned long long>(record.successor_revision),
                              strings_to(ctx, record.removed_turn_ids),
                              strings_to(ctx, record.removed_result_refs),
                              Text::to(ctx, std::move(record.cleanup_status)),
                              Text::to(ctx, std::move(record.created_at))));
            if (!row) {
                Py_DECREF(records);
                return nullptr;
            }
            PyTuple_SET_ITEM(records, i++, row);
        }
        return history_py_detail::checked(Py_BuildValue(
            "(iNKNN)", static_cast<int>(value.code), Text::to(ctx, std::move(value.field)),
            static_cast<unsigned long long>(value.context_epoch),
            strings_to(ctx, value.background_ids), records));
    }
};
template <>
struct py_backend::converter<::pal::native_v1::persistence::memory_metadata::CaptureQuery> {
    using Value = ::pal::native_v1::persistence::memory_metadata::CaptureQuery;
    static optional<Value> from(context_t& ctx, PyObject* root) {
        using namespace ::pal::native_v1::persistence::memory_metadata;
        using namespace catalog_py_detail;
        Value query;
        if (root != Py_None) {
            if (!tuple(root, 2))
                return {};
            auto* stamp = PyTuple_GET_ITEM(root, 0);
            auto* abandoned = PyTuple_GET_ITEM(root, 1);
            if (!tuple(stamp, 6))
                return {};
            auto incarnation = text(ctx, PyTuple_GET_ITEM(stamp, 0)),
                 cut_id = text(ctx, PyTuple_GET_ITEM(stamp, 1));
            auto whole = history_py_detail::integer(PyTuple_GET_ITEM(stamp, 2)),
                 intra = history_py_detail::integer(PyTuple_GET_ITEM(stamp, 3));
            auto revision = history_py_detail::integer(PyTuple_GET_ITEM(stamp, 4)),
                 generation = history_py_detail::integer(PyTuple_GET_ITEM(stamp, 5));
            if (!incarnation || !cut_id || !whole || !intra || !revision || !generation)
                return {};
            HistoryRootRecord facts{std::move(*incarnation),
                                    std::move(*cut_id),
                                    *whole,
                                    *intra,
                                    *revision,
                                    *generation,
                                    {}};
            if (abandoned != Py_None) {
                if (!tuple(abandoned, 2))
                    return {};
                auto id = text(ctx, PyTuple_GET_ITEM(abandoned, 0)),
                     phase = text(ctx, PyTuple_GET_ITEM(abandoned, 1));
                if (!id || !phase)
                    return {};
                facts.abandoned.emplace(AbandonedRun{std::move(*id), std::move(*phase)});
            }
            query.history_root.emplace(std::move(facts));
        }
        return optional<Value>(std::move(query));
    }
};
template <>
struct py_backend::converter<::pal::native_v1::persistence::memory_metadata::WriteQuery> {
    static optional<::pal::native_v1::persistence::memory_metadata::WriteQuery>
    from(context_t& ctx, PyObject* value) {
        using namespace ::pal::native_v1::persistence::memory_metadata;
        using namespace catalog_py_detail;
        if (!tuple(value, 4))
            return {};
        auto epoch = history_py_detail::integer(PyTuple_GET_ITEM(value, 0));
        auto ids = strings(ctx, PyTuple_GET_ITEM(value, 1));
        auto* rows = PyTuple_GET_ITEM(value, 2);
        if (!epoch || !ids || !PyTuple_CheckExact(rows))
            return {};
        WriteQuery query{*epoch, std::move(*ids), {}};
        query.receipts.reserve(PyTuple_GET_SIZE(rows));
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(rows); ++i) {
            auto* row = PyTuple_GET_ITEM(rows, i);
            if (!tuple(row, 12))
                return {};
            auto op = text(ctx, PyTuple_GET_ITEM(row, 0)),
                 status = text(ctx, PyTuple_GET_ITEM(row, 1));
            auto before = history_py_detail::integer(PyTuple_GET_ITEM(row, 2)),
                 after = history_py_detail::integer(PyTuple_GET_ITEM(row, 3));
            auto summary = text(ctx, PyTuple_GET_ITEM(row, 4)),
                 stamp = text(ctx, PyTuple_GET_ITEM(row, 5)),
                 successor = text(ctx, PyTuple_GET_ITEM(row, 6));
            auto revision = history_py_detail::integer(PyTuple_GET_ITEM(row, 7));
            auto turns = strings(ctx, PyTuple_GET_ITEM(row, 8)),
                 refs = strings(ctx, PyTuple_GET_ITEM(row, 9));
            auto cleanup = text(ctx, PyTuple_GET_ITEM(row, 10)),
                 created = text(ctx, PyTuple_GET_ITEM(row, 11));
            if (!op || !status || !before || !after || !summary || !stamp || !successor ||
                !revision || !turns || !refs || !cleanup || !created)
                return {};
            query.receipts.push_back({std::move(*op), std::move(*status), *before, *after,
                                      std::move(*summary), std::move(*stamp), std::move(*successor),
                                      *revision, std::move(*turns), std::move(*refs),
                                      std::move(*cleanup), std::move(*created)});
        }
        auto root = converter<CaptureQuery>::from(ctx, PyTuple_GET_ITEM(value, 3));
        if (!root)
            return {};
        query.history_root = std::move(root->history_root);
        return optional<WriteQuery>(std::move(query));
    }
};
namespace metadata_capture_py_detail {
using Packed = ::pal::native_v1::persistence::memory_metadata::WriteQuery;
inline constexpr char name[] = "pal.native.memory_metadata_capture.v1";
inline void destroy(PyObject* capsule) noexcept {
    auto* value = static_cast<Packed*>(PyCapsule_GetPointer(capsule, name));
    if (value)
        delete value;
    else
        PyErr_Clear();
}
inline PyObject* hold(Packed value) {
    auto owned = std::make_unique<Packed>(std::move(value));
    auto* capsule = PyCapsule_New(owned.get(), name, destroy);
    if (capsule)
        (void)owned.release();
    return capsule;
}
}
template <>
struct py_backend::converter<::pal::native_v1::persistence::memory_metadata::StorageValue> {
    using Value = ::pal::native_v1::persistence::memory_metadata::StorageValue;
    static optional<Value> from(context_t& ctx, PyObject* value) {
        if (PyCapsule_IsValid(value, metadata_capture_py_detail::name)) {
            auto* captured = static_cast<metadata_capture_py_detail::Packed const*>(
                PyCapsule_GetPointer(value, metadata_capture_py_detail::name));
            if (!captured)
                return {};
            return Value{*captured};
        }
        auto fixture =
            converter<::pal::native_v1::persistence::memory_metadata::WriteQuery>::from(ctx, value);
        if (!fixture)
            return {};
        return Value{std::move(*fixture)};
    }
};
template <>
struct py_backend::converter<::pal::native_v1::persistence::memory_metadata::CaptureReceipt> {
    using Value = ::pal::native_v1::persistence::memory_metadata::CaptureReceipt;
    static PyObject* to(context_t& ctx, Value value) {
        auto* incarnation =
            value.value && value.value->history_root
                ? converter<std::string>::to(ctx, value.value->history_root->incarnation)
                : Py_NewRef(Py_None);
        if (!incarnation)
            return nullptr;
        auto* pin = value.value ? metadata_capture_py_detail::hold(std::move(*value.value))
                                : Py_NewRef(Py_None);
        if (!pin) {
            Py_DECREF(incarnation);
            return nullptr;
        }
        return history_py_detail::checked(Py_BuildValue(
            "(iNNN)", static_cast<int>(value.code),
            converter<std::string>::to(ctx, std::move(value.field)), pin, incarnation));
    }
};
template <> struct py_backend::converter<::pal::native_v1::persistence::memory_metadata::Mutation> {
    static optional<::pal::native_v1::persistence::memory_metadata::Mutation>
    from(context_t& ctx, PyObject* value) {
        using namespace ::pal::native_v1::persistence::memory_metadata;
        using namespace catalog_py_detail;
        if (!tuple(value, 3))
            return {};
        auto kind = history_py_detail::integer(PyTuple_GET_ITEM(value, 0));
        auto query = converter<WriteQuery>::from(ctx, PyTuple_GET_ITEM(value, 1));
        auto identity = text(ctx, PyTuple_GET_ITEM(value, 2));
        if (!kind || *kind < static_cast<unsigned>(MutationKind::epoch) ||
            *kind > static_cast<unsigned>(MutationKind::subtract_background) || !query || !identity)
            return {};
        return Mutation{static_cast<MutationKind>(*kind), std::move(*query), std::move(*identity)};
    }
};
template <> struct py_backend::converter<::pal::native_v1::persistence::memory_metadata::Encoded> {
    static PyObject* to(context_t&, ::pal::native_v1::persistence::memory_metadata::Encoded value) {
        return history_py_detail::checked(Py_BuildValue(
            "(iN)", static_cast<int>(value.code),
            history_py_detail::checked(PyBytes_FromStringAndSize(
                reinterpret_cast<char const*>(value.bytes.data()), value.bytes.size()))));
    }
};

}
