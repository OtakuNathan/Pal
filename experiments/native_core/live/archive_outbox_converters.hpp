#pragma once
namespace portal {
template <> struct py_backend::converter<::pal::native_v1::persistence::archive_outbox::NameQuery> {
    using Value = ::pal::native_v1::persistence::archive_outbox::NameQuery;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 2))
            return {};
        auto root = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 0));
        auto name = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 1));
        if (!root || !name)
            return {};
        return Value{std::move(*root), std::move(*name)};
    }
};
template <> struct py_backend::converter<::pal::native_v1::persistence::archive_outbox::Write> {
    using Value = ::pal::native_v1::persistence::archive_outbox::Write;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 3))
            return {};
        auto operation = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 0));
        auto* value = PyTuple_GET_ITEM(raw, 1);
        auto timestamp = history_py_detail::integer(PyTuple_GET_ITEM(raw, 2));
        if (!operation || !PyBytes_CheckExact(value) || !timestamp)
            return {};
        return Value{std::move(*operation),
                     std::string(PyBytes_AS_STRING(value),
                                 static_cast<std::size_t>(PyBytes_GET_SIZE(value))),
                     *timestamp};
    }
};
template <> struct py_backend::converter<::pal::native_v1::persistence::archive_outbox::Stage> {
    using Value = ::pal::native_v1::persistence::archive_outbox::Stage;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 4))
            return {};
        auto operation = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 0));
        auto* bytes = PyTuple_GET_ITEM(raw, 1);
        auto timestamp = history_py_detail::integer(PyTuple_GET_ITEM(raw, 2));
        auto* ranges = PyTuple_GET_ITEM(raw, 3);
        if (!operation || !PyBytes_CheckExact(bytes) || !timestamp || !PyBool_Check(ranges))
            return {};
        return Value{std::move(*operation),
                     std::string(PyBytes_AS_STRING(bytes),
                                 static_cast<std::size_t>(PyBytes_GET_SIZE(bytes))),
                     *timestamp, ranges == Py_True};
    }
};
namespace archive_prepared_py_detail {
using Batch = ::pal::native_v1::persistence::archive_outbox::PreparedBatch;
inline constexpr char name[] = "pal.native.archive_prepared.v1";
inline void destroy(PyObject* capsule) noexcept {
    auto* owned = static_cast<Batch*>(PyCapsule_GetPointer(capsule, name));
    if (owned)
        delete owned;
    else
        PyErr_Clear();
}
}
template <>
struct py_backend::converter<::pal::native_v1::persistence::archive_outbox::PreparedBatch> {
    using Value = ::pal::native_v1::persistence::archive_outbox::PreparedBatch;
    static PyObject* to(context_t&, Value value) {
        auto owned = std::make_unique<Value>(std::move(value));
        auto* capsule = PyCapsule_New(owned.get(), archive_prepared_py_detail::name,
                                      archive_prepared_py_detail::destroy);
        if (capsule)
            (void)owned.release();
        return capsule;
    }
};
template <>
struct py_backend::converter<::pal::native_v1::persistence::archive_outbox::PreparedStage> {
    using Value = ::pal::native_v1::persistence::archive_outbox::PreparedStage;
    static optional<Value> from(context_t&, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 2))
            return {};
        auto* capsule = PyTuple_GET_ITEM(raw, 0);
        auto* ranges = PyTuple_GET_ITEM(raw, 1);
        if (!PyCapsule_IsValid(capsule, archive_prepared_py_detail::name) || !PyBool_Check(ranges))
            return {};
        auto* batch = static_cast<archive_prepared_py_detail::Batch const*>(
            PyCapsule_GetPointer(capsule, archive_prepared_py_detail::name));
        if (!batch)
            return {};
        // The Python capsule is alive for this synchronous converter. Copy
        // into an owning command before releasing the GIL for the effect.
        return Value{*batch, ranges == Py_True};
    }
};
template <>
struct py_backend::converter<::pal::native_v1::persistence::archive_outbox::ResetTarget> {
    using Value = ::pal::native_v1::persistence::archive_outbox::ResetTarget;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 3))
            return {};
        auto operation = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 0));
        auto target = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 1));
        auto timestamp = history_py_detail::integer(PyTuple_GET_ITEM(raw, 2));
        if (!operation || !target || !timestamp)
            return {};
        return Value{std::move(*operation), std::move(*target), *timestamp};
    }
};
template <> struct py_backend::converter<::pal::native_v1::persistence::archive_outbox::Receipt> {
    using Value = ::pal::native_v1::persistence::archive_outbox::Receipt;
    static PyObject* to(context_t&, Value value) {
        return history_py_detail::checked(Py_BuildValue("(iiii)", static_cast<int>(value.code),
                                                        static_cast<int>(value.extent),
                                                        value.system, value.cleanup));
    }
};
template <> struct py_backend::converter<::pal::native_v1::persistence::archive_outbox::Inventory> {
    using Value = ::pal::native_v1::persistence::archive_outbox::Inventory;
    static PyObject* to(context_t& ctx, Value value) {
        using Receipt = ::pal::native_v1::persistence::archive_outbox::Receipt;
        return history_py_detail::checked(
            Py_BuildValue("(NN)", converter<Receipt>::to(ctx, value.receipt),
                          catalog_py_detail::strings_to(ctx, value.names)));
    }
};
template <>
struct py_backend::converter<::pal::native_v1::persistence::archive_outbox::ReadReceipt> {
    using Value = ::pal::native_v1::persistence::archive_outbox::ReadReceipt;
    static PyObject* to(context_t& ctx, Value value) {
        using Receipt = ::pal::native_v1::persistence::archive_outbox::Receipt;
        object_ref records(history_py_detail::checked(PyTuple_New(value.records.size())),
                           ref_policy::owned);
        for (std::size_t i = 0; i < value.records.size(); ++i) {
            auto& record = value.records[i];
            auto* payload = history_py_detail::checked(
                PyBytes_FromStringAndSize(record.plaintext.data(), record.plaintext.size()));
            OPENSSL_cleanse(record.plaintext.data(), record.plaintext.size());
            PyTuple_SET_ITEM(
                records.get(), i,
                history_py_detail::checked(Py_BuildValue(
                    "(NN)", converter<std::string>::to(ctx, std::move(record.name)), payload)));
        }
        return history_py_detail::checked(
            Py_BuildValue("(NN)", converter<Receipt>::to(ctx, value.receipt), records.release()));
    }
};
template <>
struct py_backend::converter<::pal::native_v1::persistence::archive_outbox::TaskReceipt> {
    using Value = ::pal::native_v1::persistence::archive_outbox::TaskReceipt;
    static PyObject* to(context_t& ctx, Value value) {
        using Receipt = ::pal::native_v1::persistence::archive_outbox::Receipt;
        using BatchReceipt = ::pal::native_v1::persistence::archive_range::BatchReceipt;
        return history_py_detail::checked(Py_BuildValue(
            "(iNN)", static_cast<int>(value.stage), converter<Receipt>::to(ctx, value.outbox),
            converter<BatchReceipt>::to(ctx, std::move(value.ranges))));
    }
};

template <>
struct py_backend::converter<::pal::native_v1::persistence::archive_outbox::CalendarTask> {
    using Value = ::pal::native_v1::persistence::archive_outbox::CalendarTask;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 2))
            return {};
        auto operation = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 0));
        auto predecessor = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 1));
        if (!operation || !predecessor)
            return {};
        return Value{std::move(*operation), std::move(*predecessor)};
    }
};
template <>
struct py_backend::converter<::pal::native_v1::persistence::archive_outbox::DailyReceipt> {
    using Value = ::pal::native_v1::persistence::archive_outbox::DailyReceipt;
    static PyObject* to(context_t& ctx, Value value) {
        using Receipt = ::pal::native_v1::persistence::archive_outbox::TaskReceipt;
        object_ref proofs(history_py_detail::checked(PyTuple_New(value.proofs.size())),
                          ref_policy::owned);
        for (std::size_t i = 0; i < value.proofs.size(); ++i) {
            auto& part = value.proofs[i];
            PyTuple_SET_ITEM(proofs.get(), i,
                             history_py_detail::checked(Py_BuildValue(
                                 "(NNKN)", converter<std::string>::to(ctx, std::move(part.day)),
                                 archive_range_py_detail::boundary_to(ctx, std::move(part.base)),
                                 static_cast<unsigned long long>(part.size),
                                 converter<std::string>::to(ctx, std::move(part.digest)))));
        }
        return history_py_detail::checked(Py_BuildValue(
            "(NN)", converter<Receipt>::to(ctx, std::move(value.receipt)), proofs.release()));
    }
};

template <>
struct py_backend::converter<::pal::native_v1::persistence::archive_outbox::Checkpoint> {
    using Value = ::pal::native_v1::persistence::archive_outbox::Checkpoint;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        using catalog_py_detail::text;
        using catalog_py_detail::tuple;
        if (!tuple(raw, 3))
            return {};
        auto incarnation = text(ctx, PyTuple_GET_ITEM(raw, 0));
        auto* live = PyTuple_GET_ITEM(raw, 1);
        auto ids = catalog_py_detail::strings(ctx, PyTuple_GET_ITEM(raw, 2));
        if (!incarnation || !PyTuple_CheckExact(live) || !ids)
            return {};
        Value out{std::move(*incarnation), {}, std::move(*ids)};
        out.live.reserve(PyTuple_GET_SIZE(live));
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(live); ++i) {
            auto* raw_key = PyTuple_GET_ITEM(live, i);
            if (!tuple(raw_key, 2))
                return {};
            auto source = text(ctx, PyTuple_GET_ITEM(raw_key, 0));
            auto key = text(ctx, PyTuple_GET_ITEM(raw_key, 1));
            if (!source || !key)
                return {};
            out.live.emplace_back(std::move(*source), std::move(*key));
        }
        return out;
    }
};
template <>
struct py_backend::converter<::pal::native_v1::persistence::archive_outbox::ExpectedRecord> {
    using Value = ::pal::native_v1::persistence::archive_outbox::ExpectedRecord;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        if (!catalog_py_detail::tuple(raw, 2))
            return {};
        auto name = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 0));
        auto digest = catalog_py_detail::text(ctx, PyTuple_GET_ITEM(raw, 1));
        if (!name || !digest)
            return {};
        return Value{std::move(*name), std::move(*digest)};
    }
};
template <> struct py_backend::converter<::pal::native_v1::persistence::archive_outbox::Promotion> {
    using Value = ::pal::native_v1::persistence::archive_outbox::Promotion;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        using namespace ::pal::native_v1::persistence::archive_outbox;
        if (!catalog_py_detail::tuple(raw, 3))
            return {};
        auto expected = converter<ExpectedRecord>::from(ctx, PyTuple_GET_ITEM(raw, 0));
        auto checkpoint = converter<Checkpoint>::from(ctx, PyTuple_GET_ITEM(raw, 1));
        auto timestamp = history_py_detail::integer(PyTuple_GET_ITEM(raw, 2));
        if (!expected || !checkpoint || !timestamp)
            return {};
        return Value{std::move(*expected), std::move(*checkpoint), *timestamp};
    }
};
template <>
struct py_backend::converter<::pal::native_v1::persistence::archive_outbox::RevisionReceipt> {
    using Value = ::pal::native_v1::persistence::archive_outbox::RevisionReceipt;
    static PyObject* to(context_t& ctx, Value value) {
        using Receipt = ::pal::native_v1::persistence::archive_outbox::Receipt;
        return history_py_detail::checked(
            Py_BuildValue("(NN)", converter<Receipt>::to(ctx, value.receipt),
                          converter<std::string>::to(ctx, std::move(value.digest))));
    }
};
template <>
struct py_backend::converter<::pal::native_v1::persistence::archive_outbox::PlanReceipt> {
    using Value = ::pal::native_v1::persistence::archive_outbox::PlanReceipt;
    static PyObject* to(context_t& ctx, Value value) {
        using Receipt = ::pal::native_v1::persistence::archive_outbox::Receipt;
        using Text = converter<std::string>;
        object_ref entries(history_py_detail::checked(PyTuple_New(value.entries.size())),
                           ref_policy::owned);
        for (std::size_t i = 0; i < value.entries.size(); ++i) {
            auto& entry = value.entries[i];
            auto* payload = Py_NewRef(Py_None);
            if (entry.cold_payload) {
                Py_DECREF(payload);
                payload = history_py_detail::checked(PyBytes_FromStringAndSize(
                    entry.cold_payload->data(), entry.cold_payload->size()));
                OPENSSL_cleanse(entry.cold_payload->data(), entry.cold_payload->size());
            }
            PyTuple_SET_ITEM(
                entries.get(), i,
                history_py_detail::checked(Py_BuildValue(
                    "(NNNNiiOiN)", Text::to(ctx, std::move(entry.name)),
                    Text::to(ctx, std::move(entry.operation)),
                    Text::to(ctx, std::move(entry.timezone)),
                    Text::to(ctx, std::move(entry.digest)), static_cast<int>(entry.state),
                    static_cast<int>(entry.mode), entry.planned ? Py_True : Py_False,
                    static_cast<int>(entry.disposition), payload)));
        }
        return history_py_detail::checked(
            Py_BuildValue("(NN)", converter<Receipt>::to(ctx, value.receipt), entries.release()));
    }
};
template <>
struct py_backend::converter<::pal::native_v1::persistence::archive_outbox::ReconcileQuery> {
    using Value = ::pal::native_v1::persistence::archive_outbox::ReconcileQuery;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        if (!PyTuple_CheckExact(raw) || PyTuple_GET_SIZE(raw) != 2 ||
            !PyBool_Check(PyTuple_GET_ITEM(raw, 1)))
            return {};
        auto checkpoint =
            converter<::pal::native_v1::persistence::archive_outbox::Checkpoint>::from(
                ctx, PyTuple_GET_ITEM(raw, 0));
        if (!checkpoint)
            return {};
        return Value{std::move(*checkpoint), PyTuple_GET_ITEM(raw, 1) == Py_True};
    }
};
template <>
struct py_backend::converter<::pal::native_v1::persistence::archive_outbox::ReconcileReceipt> {
    using Value = ::pal::native_v1::persistence::archive_outbox::ReconcileReceipt;
    static PyObject* to(context_t& ctx, Value value) {
        using namespace ::pal::native_v1::persistence::archive_outbox;
        using Membership = ::pal::native_v1::persistence::archive_range::MembershipReceipt;
        py_backend::object_ref joined(history_py_detail::checked(PyTuple_New(value.joined.size())),
                                      py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < value.joined.size(); ++i)
            PyTuple_SET_ITEM(joined.get(), i,
                             history_py_detail::checked(
                                 converter<DailyReceipt>::to(ctx, std::move(value.joined[i]))));
        return history_py_detail::checked(Py_BuildValue(
            "(iNNNN)", static_cast<int>(value.stage), converter<Receipt>::to(ctx, value.receipt),
            joined.release(), converter<PlanReceipt>::to(ctx, std::move(value.legacy)),
            converter<Membership>::to(ctx, std::move(value.membership))));
    }
};

}
