#pragma once
namespace portal {
template <> struct py_backend::converter<pal_live::CompactSeedPins> {
    static optional<pal_live::CompactSeedPins> from(context_t& ctx, PyObject* value) {
        flux_foundry::lite_ptr<const ::pal::native_v1::ir::Json> prefix;
        ::pal::native_v1::model::replay::CompactMarkerPin marker;
#ifdef PAL_NATIVE_MODEL_SERVICE
        if (PyTuple_CheckExact(value)) {
            if (PyTuple_GET_SIZE(value) != 2)
                return {};
            auto* secondary = PyTuple_GET_ITEM(value, 1);
            if (auto sealed = converter<::pal::native_v1::model::replay::CompactMarkerPin>::from(
                    ctx, secondary))
                marker = std::move(*sealed);
            else {
                auto view = converter<pal_live::CompactPrefixView>::from(ctx, secondary);
                if (!view)
                    return {};
                prefix = std::move(view->value);
            }
            value = PyTuple_GET_ITEM(value, 0);
        }
#endif
        auto output =
            converter<::pal::native_v1::model::replay::CompactOutputPin>::from(ctx, value);
        if (!output)
            return {};
        return pal_live::CompactSeedPins{std::move(*output), std::move(prefix), std::move(marker)};
    }
};
namespace table_py_detail {
using namespace ::pal::native_v1::history;
inline optional<std::vector<std::string>> route_strings(py_backend::context_t& ctx,
                                                        PyObject* value) {
    if (!PyTuple_CheckExact(value))
        return {};
    std::vector<std::string> strings;
    strings.reserve(PyTuple_GET_SIZE(value));
    for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(value); ++i) {
        auto text = py_backend::converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, i));
        if (!text)
            return {};
        strings.push_back(std::move(*text));
    }
    return strings;
}
inline PyObject* replay_bindings(py_backend::context_t& ctx, ProjectionFacts const& facts) {
    py_backend::object_ref bindings(
        history_py_detail::checked(PyTuple_New(facts.replay_bindings.size())),
        py_backend::ref_policy::owned);
    std::size_t index = 0;
    for (auto const& item : facts.replay_bindings) {
        py_backend::object_ref identity(history_py_detail::checked(PyTuple_New(item.size())),
                                        py_backend::ref_policy::owned);
        for (std::size_t j = 0; j < item.size(); ++j)
            PyTuple_SET_ITEM(
                identity.get(), j,
                history_py_detail::checked(py_backend::converter<std::string>::to(ctx, item[j])));
        PyTuple_SET_ITEM(bindings.get(), index++, identity.release());
    }
    return bindings.release();
}
inline PyObject* number(std::uint64_t n) {
    return history_py_detail::checked(PyLong_FromUnsignedLongLong(n));
}
inline PyObject* diagnostic(py_backend::context_t& ctx, TableOutcome const& o) {
    return py_backend::converter<std::string>::to(ctx, std::string(o.diagnostic));
}
inline PyObject* keys(py_backend::context_t& ctx, std::vector<TurnKey> const& values) {
    py_backend::object_ref out(history_py_detail::checked(PyTuple_New(values.size())),
                               py_backend::ref_policy::owned);
    for (std::size_t i = 0; i < values.size(); ++i) {
        py_backend::object_ref key(history_py_detail::checked(PyTuple_New(2)),
                                   py_backend::ref_policy::owned);
        PyTuple_SET_ITEM(key.get(), 0, py_backend::converter<std::string>::to(ctx, values[i].id));
        PyTuple_SET_ITEM(key.get(), 1, number(values[i].token));
        PyTuple_SET_ITEM(out.get(), i, key.release());
    }
    return out.release();
}
inline PyObject* tokens(std::vector<std::uint64_t> const& values) {
    py_backend::object_ref tuple(history_py_detail::checked(PyTuple_New(values.size())),
                                 py_backend::ref_policy::owned);
    for (std::size_t i = 0; i < values.size(); ++i)
        PyTuple_SET_ITEM(tuple.get(), i, number(values[i]));
    return tuple.release();
}
}
template <> struct py_backend::converter<::pal::native_v1::history::EffortRoute> {
    static optional<::pal::native_v1::history::EffortRoute> from(context_t& ctx, PyObject* row) {
        if (!PyTuple_Check(row) || PyTuple_GET_SIZE(row) != 4)
            return {};
        auto read = [&](PyObject* item) { return converter<std::string>::from(ctx, item); };
        auto model = read(PyTuple_GET_ITEM(row, 0)), shape = read(PyTuple_GET_ITEM(row, 1)),
             origin = read(PyTuple_GET_ITEM(row, 2));
        auto ids = table_py_detail::route_strings(ctx, PyTuple_GET_ITEM(row, 3));
        if (!model || !shape || !origin || !ids || ids->empty())
            return {};
        return ::pal::native_v1::history::EffortRoute{std::move(*model), std::move(*shape),
                                                      std::move(*origin), std::move(*ids)};
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::CheckpointCursor> {
    static optional<::pal::native_v1::history::CheckpointCursor> from(context_t& ctx,
                                                                      PyObject* value) {
        using namespace ::pal::native_v1::history;
        if (!PyTuple_CheckExact(value) || PyTuple_GET_SIZE(value) != 2)
            return {};
        auto table = history_py_detail::integer(PyTuple_GET_ITEM(value, 0));
        auto* keys = PyTuple_GET_ITEM(value, 1);
        if (!table || !PyTuple_CheckExact(keys))
            return {};
        CheckpointCursor out{*table, {}};
        out.keys.reserve(PyTuple_GET_SIZE(keys));
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(keys); ++i) {
            auto* pair = PyTuple_GET_ITEM(keys, i);
            if (!PyTuple_CheckExact(pair) || PyTuple_GET_SIZE(pair) != 2)
                return {};
            auto id = converter<std::string>::from(ctx, PyTuple_GET_ITEM(pair, 0));
            auto token = history_py_detail::integer(PyTuple_GET_ITEM(pair, 1));
            if (!id || !token)
                return {};
            out.keys.push_back({std::move(*id), *token});
        }
        return out;
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::TableCheckpoint> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::history::TableCheckpoint value) {
        py_backend::object_ref out(history_py_detail::checked(PyTuple_New(6)),
                                   py_backend::ref_policy::owned);
        PyTuple_SET_ITEM(
            out.get(), 0,
            history_py_detail::checked(PyLong_FromLong(static_cast<int>(value.outcome.code))));
        PyTuple_SET_ITEM(out.get(), 1, table_py_detail::diagnostic(ctx, value.outcome));
        PyTuple_SET_ITEM(out.get(), 2, table_py_detail::number(value.cursor.table));
        PyTuple_SET_ITEM(out.get(), 3, table_py_detail::keys(ctx, value.cursor.keys));
        PyTuple_SET_ITEM(out.get(), 4,
                         value.outcome
                             ? history_py_detail::checked(
                                   checkpoint_payload_py_detail::hold({std::move(value.payload)}))
                             : Py_NewRef(Py_None));
        PyTuple_SET_ITEM(out.get(), 5, converter<std::string>::to(ctx, value.references));
        return out.release();
    }
};
template <>
struct py_backend::converter<::pal::native_v1::persistence::archive_reference::ResetRequest> {
    using Value = ::pal::native_v1::persistence::archive_reference::ResetRequest;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        auto fields = table_py_detail::route_strings(ctx, raw);
        if (!fields || fields->size() != 3)
            return {};
        return Value{std::move((*fields)[0]), std::move((*fields)[1]), std::move((*fields)[2])};
    }
};
namespace reset_recovery_py_detail {
using Checkpoint = ::pal::native_v1::history::ResetRecoveryProof;
inline constexpr char name[] = "pal.native.reset_recovery.v2";
inline void destroy(PyObject* capsule) noexcept {
    auto* value = static_cast<Checkpoint*>(PyCapsule_GetPointer(capsule, name));
    if (value)
        delete value;
    else
        PyErr_Clear();
}
inline PyObject* hold(Checkpoint value) {
    auto owned = std::make_unique<Checkpoint>(std::move(value));
    auto* capsule = PyCapsule_New(owned.get(), name, destroy);
    if (capsule)
        (void)owned.release();
    return capsule;
}
}
template <> struct py_backend::converter<::pal::native_v1::history::ResetRecoveryRead> {
    using Value = ::pal::native_v1::history::ResetRecoveryRead;
    static optional<Value> from(context_t&, PyObject* capsule) {
        if (!PyCapsule_IsValid(capsule, reset_recovery_py_detail::name))
            return {};
        auto* checkpoint = static_cast<reset_recovery_py_detail::Checkpoint const*>(
            PyCapsule_GetPointer(capsule, reset_recovery_py_detail::name));
        if (!checkpoint)
            return {};
        // Only the explicit rollback read copies the detached proof. Its
        // sealed message series are immutable, and encoding happens afterward.
        return Value{*checkpoint};
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::TableResetArchiveCheckpoint> {
    using Value = ::pal::native_v1::history::TableResetArchiveCheckpoint;
    static PyObject* to(context_t& ctx, Value value) {
        using namespace ::pal::native_v1::history;
        object_ref prepared(
            value.batch
                ? history_py_detail::checked(
                      converter<::pal::native_v1::persistence::archive_outbox::PreparedBatch>::to(
                          ctx, std::move(*value.batch)))
                : Py_NewRef(Py_None),
            ref_policy::owned);
        object_ref archive_detail(
            history_py_detail::checked(table_py_detail::diagnostic(ctx, value.archive_outcome)),
            ref_policy::owned);
        object_ref legacy(history_py_detail::checked(
                              converter<std::string>::to(ctx, std::move(value.legacy_rows))),
                          ref_policy::owned);
        object_ref archive(history_py_detail::checked(Py_BuildValue(
                               "(iNNN)", static_cast<int>(value.archive_outcome.code),
                               archive_detail.release(), legacy.release(), prepared.release())),
                           ref_policy::owned);
        auto code = static_cast<int>(value.checkpoint.outcome.code);
        object_ref detail(
            history_py_detail::checked(table_py_detail::diagnostic(ctx, value.checkpoint.outcome)),
            ref_policy::owned);
        object_ref refs(history_py_detail::checked(
                            converter<std::string>::to(ctx, value.checkpoint.references)),
                        ref_policy::owned);
        object_ref recovery(value.checkpoint.outcome
                                ? history_py_detail::checked(
                                      reset_recovery_py_detail::hold(std::move(value.checkpoint)))
                                : Py_NewRef(Py_None),
                            ref_policy::owned);
        object_ref checkpoint(
            history_py_detail::checked(Py_BuildValue("(iNNN)", code, detail.release(),
                                                     refs.release(), recovery.release())),
            ref_policy::owned);
        return history_py_detail::checked(
            Py_BuildValue("(NN)", checkpoint.release(), archive.release()));
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::TableArchiveCheckpoint> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::history::TableArchiveCheckpoint value) {
        using namespace ::pal::native_v1::history;
        auto archive = history_py_detail::checked(
            Py_BuildValue("(iNNNNKKN)", static_cast<int>(value.archive_outcome.code),
                          table_py_detail::diagnostic(ctx, value.archive_outcome),
                          converter<std::string>::to(ctx, std::move(value.archive_rows)),
                          catalog_py_detail::strings_to(ctx, value.compact_ids),
                          converter<std::string>::to(ctx, std::move(value.archive_identities)),
                          static_cast<unsigned long long>(value.index_projected),
                          static_cast<unsigned long long>(value.index_reused),
                          PyBool_FromLong(value.index_cache_hit)));
        return history_py_detail::checked(Py_BuildValue(
            "(NN)", converter<TableCheckpoint>::to(ctx, std::move(value.checkpoint)), archive));
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::TableCutExtent> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::history::TableCutExtent const& value) {
        return history_py_detail::checked(Py_BuildValue(
            "(iNNN)", static_cast<int>(value.outcome.code),
            table_py_detail::diagnostic(ctx, value.outcome), table_py_detail::number(value.total),
            table_py_detail::number(value.boundary_messages)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::TableRestoreStamp> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::history::TableRestoreStamp const& value) {
        auto* stamp = value.stamp
                          ? converter<::pal::native_v1::history::OwnerStamp>::to(ctx, *value.stamp)
                          : Py_NewRef(Py_None);
        return history_py_detail::checked(
            Py_BuildValue("(iNN)", static_cast<int>(value.outcome.code),
                          table_py_detail::diagnostic(ctx, value.outcome), stamp));
    }
};
namespace table_py_detail {
inline PyObject* projection(py_backend::context_t& ctx, TableProjectionBatch const& value,
                            bool include_facts,
                            ::pal::native_v1::ir::ActiveInput const& active = {}) {
    using namespace table_py_detail;
    py_backend::object_ref ids(history_py_detail::checked(PyTuple_New(value.ids.size())),
                               py_backend::ref_policy::owned);
    for (std::size_t i = 0; i < value.ids.size(); ++i)
        PyTuple_SET_ITEM(
            ids.get(), i,
            history_py_detail::checked(py_backend::converter<std::string>::to(ctx, value.ids[i])));
    if (!include_facts) {
        auto* batch =
            py_backend::converter<::pal::native_v1::ir::MessageBatch>::to(ctx, value.messages);
        if (!batch)
            return nullptr;
        return history_py_detail::checked(Py_BuildValue(
            "(iNNNNN)", static_cast<int>(value.outcome.code), diagnostic(ctx, value.outcome),
            number(value.table), number(value.token.value), ids.release(), batch));
    }
    py_backend::object_ref bindings(replay_bindings(ctx, value.facts),
                                    py_backend::ref_policy::owned);
    auto const& f = value.facts;
    // Ordinary active projection can include current authored guidance.
    // Expose its compact-scope proof separately from shape admission facts.
    auto* fact_value =
        active
            ? Py_BuildValue("(NNNNNNN)", PyBool_FromLong(f.image), PyBool_FromLong(f.native_window),
                            PyBool_FromLong(f.unbound_reasoning), PyBool_FromLong(f.effort_update),
                            bindings.release(), PyBool_FromLong(f.scoped_instruction),
                            PyBool_FromLong(f.control_exact))
            : Py_BuildValue("(NNNNNN)", PyBool_FromLong(f.image), PyBool_FromLong(f.native_window),
                            PyBool_FromLong(f.unbound_reasoning), PyBool_FromLong(f.effort_update),
                            bindings.release(), PyBool_FromLong(f.scoped_instruction));
    py_backend::object_ref facts(history_py_detail::checked(fact_value),
                                 py_backend::ref_policy::owned);
    auto* batch =
        active ? py_backend::converter<::pal::native_v1::ir::ActiveInput>::to(ctx, active)
               : py_backend::converter<::pal::native_v1::ir::MessageBatch>::to(ctx, value.messages);
    if (!batch)
        return nullptr;
    return history_py_detail::checked(Py_BuildValue(
        "(iNNNNNN)", static_cast<int>(value.outcome.code), diagnostic(ctx, value.outcome),
        number(value.table), number(value.token.value), ids.release(), batch, facts.release()));
}
}
template <> struct py_backend::converter<::pal::native_v1::history::TableProjectionBatch> {
    static PyObject* to(context_t& ctx,
                        ::pal::native_v1::history::TableProjectionBatch const& value) {
        return table_py_detail::projection(ctx, value, false);
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::ProjectionHead> {
    static optional<::pal::native_v1::history::ProjectionHead> from(context_t& ctx,
                                                                    PyObject* value) {
        using namespace ::pal::native_v1;
        if (auto batch = converter<ir::MessageBatch>::from(ctx, value))
            return history::ProjectionHead(std::move(*batch));
        if (auto active = converter<ir::ActiveInput>::from(ctx, value))
            return history::ProjectionHead(std::move(*active));
        return {};
    }
};
namespace selected_seed_py_detail {
using Facts = ::pal::native_v1::history::SelectedSeedFacts;
inline constexpr char name[] = "pal.native.selected_seed_facts.v1";
inline void destroy(PyObject* capsule) noexcept {
    auto* value = static_cast<Facts*>(PyCapsule_GetPointer(capsule, name));
    delete value;
}
}
template <> struct py_backend::converter<::pal::native_v1::history::SelectedSeedFacts> {
    using Facts = ::pal::native_v1::history::SelectedSeedFacts;
    static optional<Facts> from(context_t&, PyObject* value) {
        if (!PyCapsule_IsValid(value, selected_seed_py_detail::name))
            return {};
        return *static_cast<Facts const*>(
            PyCapsule_GetPointer(value, selected_seed_py_detail::name));
    }
    static PyObject* to(context_t&, Facts value) {
        auto owned = std::unique_ptr<Facts>(new (std::nothrow) Facts(std::move(value)));
        if (!owned)
            return PyErr_NoMemory();
        auto* capsule = PyCapsule_New(owned.get(), selected_seed_py_detail::name,
                                      selected_seed_py_detail::destroy);
        if (capsule)
            (void)owned.release();
        return capsule;
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::SelectedSeedRequest> {
    using Input = ::pal::native_v1::history::SelectedSeedRequest;
    static optional<Input> from(context_t& ctx, PyObject* value) {
        auto invalid = [] {
            Input bad;
            bad.valid = false;
            return bad;
        };
        if (!PyTuple_CheckExact(value) || PyTuple_GET_SIZE(value) != 6)
            return invalid();
        auto facts = converter<::pal::native_v1::history::SelectedSeedFacts>::from(
            ctx, PyTuple_GET_ITEM(value, 0));
        auto source = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 1));
        auto whole = history_py_detail::integer(PyTuple_GET_ITEM(value, 2));
        auto intra = history_py_detail::integer(PyTuple_GET_ITEM(value, 3));
        auto* active = PyTuple_GET_ITEM(value, 4);
        auto* tail = PyTuple_GET_ITEM(value, 5);
        if (!facts || !source || !whole || !intra || !PyBool_Check(tail) ||
            *whole > std::numeric_limits<std::size_t>::max() ||
            *intra > std::numeric_limits<std::size_t>::max())
            return invalid();
        Input input{true,
                    std::move(*facts),
                    std::move(*source),
                    {static_cast<std::size_t>(*whole), static_cast<std::size_t>(*intra)},
                    {},
                    tail == Py_True};
        if (active != Py_None) {
            auto pin = converter<::pal::native_v1::history::ProjectionHead>::from(ctx, active);
            if (!pin)
                return invalid();
            input.active = std::move(*pin);
        }
        return input;
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::TableSeedProjection> {
    static PyObject* to(context_t& ctx,
                        ::pal::native_v1::history::TableSeedProjection const& value) {
        py_backend::object_ref wire(table_py_detail::projection(ctx, value.wire, true),
                                    py_backend::ref_policy::owned);
        if (!wire.get())
            return nullptr;
        auto* raw = converter<::pal::native_v1::ir::MessageBatch>::to(ctx, value.raw);
        if (!raw)
            return nullptr;
        return history_py_detail::checked(Py_BuildValue("(NN)", wire.release(), raw));
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::TableProjectionWithFacts> {
    static PyObject* to(context_t& ctx,
                        ::pal::native_v1::history::TableProjectionWithFacts const& value) {
        return table_py_detail::projection(ctx, value.batch, true);
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::TableNumber> {
    static optional<::pal::native_v1::history::TableNumber> from(context_t&, PyObject* value) {
        auto n = history_py_detail::integer(value);
        if (!n)
            return {};
        return optional<::pal::native_v1::history::TableNumber>({*n});
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::TurnInputs> {
    static optional<::pal::native_v1::history::TurnInputs> from(context_t& ctx, PyObject* value) {
        if (!PyTuple_CheckExact(value))
            return {};
        ::pal::native_v1::history::TurnInputs input;
        input.payloads.reserve(PyTuple_GET_SIZE(value));
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(value); ++i) {
            auto text = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, i));
            if (!text)
                return {};
            input.payloads.push_back(std::move(*text));
        }
        return optional<::pal::native_v1::history::TurnInputs>(std::move(input));
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::RecordAction> {
    static optional<::pal::native_v1::history::RecordAction> from(context_t& ctx, PyObject* value) {
        using namespace ::pal::native_v1::history;
        if (!PyTuple_CheckExact(value) || PyTuple_GET_SIZE(value) < 1)
            return {};
        auto tag = history_py_detail::integer(PyTuple_GET_ITEM(value, 0));
        if (!tag)
            return {};
        if (*tag == 1 && PyTuple_GET_SIZE(value) == 3) {
            auto id = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 1));
            auto* required = PyTuple_GET_ITEM(value, 2);
            if (!id || !PyBool_Check(required))
                return {};
            return RecordAction{DiscardAction{std::move(*id), required == Py_True}};
        }
        if (*tag == 2 && PyTuple_GET_SIZE(value) == 4) {
            auto text = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 1));
            auto stamp = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 2));
            auto* partial = PyTuple_GET_ITEM(value, 3);
            if (!text || !stamp || !PyBool_Check(partial))
                return {};
            return RecordAction{
                ReplyAction{std::move(*text), std::move(*stamp), partial == Py_True}};
        }
        if (*tag == 3 && PyTuple_GET_SIZE(value) == 8) {
            auto kind = history_py_detail::integer(PyTuple_GET_ITEM(value, 1));
            auto keep = history_py_detail::integer(PyTuple_GET_ITEM(value, 2));
            auto reason = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 3));
            auto root = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 4));
            auto messages = converter<TurnInputs>::from(ctx, PyTuple_GET_ITEM(value, 5));
            auto* filter = PyTuple_GET_ITEM(value, 6);
            auto* rollback = PyTuple_GET_ITEM(value, 7);
            if (!kind || *kind < 1 || *kind > 3 || !keep || !reason || !root || !messages ||
                !PyBool_Check(filter) || !PyBool_Check(rollback))
                return {};
            return RecordAction{CloseAction{
                static_cast<CloseKind>(*kind), *keep, std::move(*reason), std::move(*root),
                std::move(*messages), filter == Py_True, rollback == Py_True}};
        }
        return {};
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::ContextAppend> {
    static optional<::pal::native_v1::history::ContextAppend> from(context_t& ctx,
                                                                   PyObject* value) {
        using namespace ::pal::native_v1::history;
        if (!PyTuple_CheckExact(value) || PyTuple_GET_SIZE(value) != 6)
            return {};
        auto kind = history_py_detail::integer(PyTuple_GET_ITEM(value, 0));
        auto inputs = converter<TurnInputs>::from(ctx, PyTuple_GET_ITEM(value, 1));
        if (!kind || *kind < 1 || *kind > 4 || !inputs)
            return {};
        std::optional<std::uint64_t> expected;
        auto* prior = PyTuple_GET_ITEM(value, 2);
        if (prior != Py_None) {
            auto number = history_py_detail::integer(prior);
            if (!number)
                return {};
            expected = *number;
        }
        auto ns = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 3));
        auto payload = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 4));
        auto timestamp = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 5));
        if (!ns || !payload || !timestamp)
            return {};
        return ContextAppend{static_cast<ContextAppendKind>(*kind),
                             std::move(*inputs),
                             expected,
                             std::move(*ns),
                             std::move(*payload),
                             std::move(*timestamp)};
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::GenerationEffort> {
    static optional<::pal::native_v1::history::GenerationEffort> from(context_t& ctx,
                                                                      PyObject* row) {
        using namespace ::pal::native_v1::history;
        if (!PyTuple_Check(row) || PyTuple_GET_SIZE(row) != 5)
            return {};
        auto item = [&](int n) { return PyTuple_GET_ITEM(row, n); };
        auto route = converter<EffortRoute>::from(ctx, item(0));
        auto incarnation = converter<std::string>::from(ctx, item(1));
        auto generation = history_py_detail::integer(item(2));
        auto levels = table_py_detail::route_strings(ctx, item(3));
        if (!route || !incarnation || !generation || !levels || !PyBool_Check(item(4)))
            return {};
        return GenerationEffort{std::move(*route), std::move(*incarnation), *generation,
                                std::move(*levels), item(4) == Py_True};
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::EffortPolicy> {
    static optional<::pal::native_v1::history::EffortPolicy> from(context_t& ctx, PyObject* value) {
        using namespace ::pal::native_v1::history;
        if (!PyTuple_Check(value) || PyTuple_GET_SIZE(value) != 7)
            return {};
        auto item = [&](int n) { return PyTuple_GET_ITEM(value, n); };
        auto route = converter<EffortRoute>::from(ctx, item(0));
        auto incarnation = converter<std::string>::from(ctx, item(1));
        auto generation = history_py_detail::integer(item(2));
        auto desired = converter<std::string>::from(ctx, item(3));
        auto levels = table_py_detail::route_strings(ctx, item(4)),
             append = table_py_detail::route_strings(ctx, item(5));
        if (!route || !incarnation || !generation || !desired || !levels || !append ||
            !PyBool_Check(item(6)))
            return {};
        return EffortPolicy{std::move(*route),   std::move(*incarnation), *generation,
                            std::move(*desired), std::move(*levels),      std::move(*append),
                            item(6) == Py_True};
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::OpeningInput> {
    static optional<::pal::native_v1::history::OpeningInput> from(context_t& ctx, PyObject* value) {
        using namespace ::pal::native_v1::history;
        if (!PyTuple_CheckExact(value) || PyTuple_GET_SIZE(value) != 4)
            return {};
        auto read = [&](PyObject* item) { return converter<std::string>::from(ctx, item); };
        auto metadata = read(PyTuple_GET_ITEM(value, 0));
        if (!metadata)
            return {};
        OpeningInput out{std::move(*metadata), {}, {}, {}};
        auto effort = PyTuple_GET_ITEM(value, 3);
        if (PyTuple_Check(effort)) {
            auto policy = converter<EffortPolicy>::from(ctx, effort);
            if (!policy)
                return {};
            out.effort.emplace<EffortPolicy>(std::move(*policy));
        } else {
            auto update = read(effort);
            if (!update)
                return {};
            out.effort.emplace<std::string>(std::move(*update));
        }
        auto stamp = PyTuple_GET_ITEM(value, 2);
        auto body = PyTuple_GET_ITEM(value, 1);
        if (PyBool_Check(stamp)) {
            auto handle = converter<RegisteredBody>::from(ctx, body);
            if (!handle)
                return {};
            out.source.emplace<RegisteredOpening>(std::move(*handle), stamp == Py_True);
            return out;
        }
        if (stamp != Py_None) {
            auto timestamp = read(stamp);
            if (!timestamp)
                return {};
            out.timestamp.emplace(std::move(*timestamp));
        }
        if (PyTuple_CheckExact(body)) {
            if (PyTuple_GET_SIZE(body) != 4)
                return {};
            auto id = read(PyTuple_GET_ITEM(body, 0)), text = read(PyTuple_GET_ITEM(body, 1)),
                 meta = read(PyTuple_GET_ITEM(body, 2)), kind = read(PyTuple_GET_ITEM(body, 3));
            if (!id || !text || !meta || !kind)
                return {};
            out.source.emplace<IngressMessage>(
                IngressText{std::move(*id), std::move(*text), std::move(*meta), std::move(*kind)});
        } else if (body != Py_None) {
            auto payload = read(body);
            if (!payload)
                return {};
            out.source.emplace<IngressMessage>(std::move(*payload));
        }
        return out;
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::InterjectionAppend> {
    static optional<::pal::native_v1::history::InterjectionAppend> from(context_t& ctx,
                                                                        PyObject* value) {
        using namespace ::pal::native_v1::history;
        if (!PyTuple_CheckExact(value))
            return {};
        auto width = PyTuple_GET_SIZE(value);
        if (width != 3 && width != 5)
            return {};
        auto* members = PyTuple_GET_ITEM(value, 0);
        auto* tracking = PyTuple_GET_ITEM(value, 1);
        auto timestamp = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 2));
        if (!PyTuple_CheckExact(members) || !PyBool_Check(tracking) || !timestamp)
            return {};
        InterjectionAppend out{{}, tracking == Py_True, std::move(*timestamp)};
        notice_py_detail::RegisteredPrefix const* prefix = nullptr;
        auto rows = static_cast<std::size_t>(PyTuple_GET_SIZE(members));
        auto count = rows;
        if (width == 5) {
            auto* capsule = PyTuple_GET_ITEM(value, 3);
            auto limit = history_py_detail::integer(PyTuple_GET_ITEM(value, 4));
            if (!limit || !*limit || !PyCapsule_IsValid(capsule, notice_py_detail::prefix_name))
                return {};
            prefix = static_cast<notice_py_detail::RegisteredPrefix const*>(
                PyCapsule_GetPointer(capsule, notice_py_detail::prefix_name));
            if (*limit > prefix->members.size())
                return {};
            out.opening_turn = prefix->turn;
            count = static_cast<std::size_t>(*limit);
        }
        out.members.reserve(count);
        std::size_t consumed = 0;
        for (std::size_t i = 0; i < count; ++i) {
            if (prefix && prefix->members[i]) {
                out.members.emplace_back(prefix->members[i]);
                continue;
            }
            if (consumed >= rows)
                return {};
            auto member = converter<InterjectionMember>::from(
                ctx, PyTuple_GET_ITEM(members, static_cast<Py_ssize_t>(consumed++)));
            if (!member)
                return {};
            out.members.push_back(std::move(*member));
        }
        if (consumed != rows)
            return {};
        return out;
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::ToolSuccessHint> {
    static optional<::pal::native_v1::history::ToolSuccessHint> from(context_t& ctx,
                                                                     PyObject* value) {
        if (!PyTuple_CheckExact(value) || PyTuple_GET_SIZE(value) != 2)
            return {};
        auto* alias = PyTuple_GET_ITEM(value, 0);
        auto* body = PyTuple_GET_ITEM(value, 1);
        if (!PyUnicode_CheckExact(alias) || !PyUnicode_CheckExact(body))
            return {};
        auto name = converter<std::string>::from(ctx, alias);
        auto text = converter<std::string>::from(ctx, body);
        if (!name || !text)
            return {};
        return ::pal::native_v1::history::ToolSuccessHint{std::move(*name), std::move(*text)};
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::ToolResultPublicationInput> {
    static optional<::pal::native_v1::history::ToolResultPublicationInput> from(context_t& ctx,
                                                                                PyObject* value) {
        using namespace ::pal::native_v1;
        if (!PyTuple_CheckExact(value) || PyTuple_GET_SIZE(value) != 11)
            return {};
        history::ToolResultPublicationInput input;
        auto& result = input.result.value;
        auto text = [&](PyObject* item, std::string& destination) {
            auto field = converter<std::string>::from(ctx, item);
            if (!field)
                return false;
            destination = std::move(*field);
            return true;
        };
        auto open = [&](PyObject* item, std::optional<std::string>& destination) {
            if (item == Py_None)
                return true;
            auto field = converter<std::string>::from(ctx, item);
            if (!field)
                return false;
            destination = std::move(*field);
            return true;
        };
        auto item = [&](Py_ssize_t i) { return PyTuple_GET_ITEM(value, i); };
        if (!text(item(0), result.call_id) || !text(item(1), result.name) ||
            !text(item(2), result.content) || !PyBool_Check(item(3)) ||
            !text(item(4), result.status) || !open(item(5), input.result.structured_json) ||
            !open(item(6), input.result.context_delivery_json) ||
            !text(item(7), result.replay_result_ref))
            return {};
        result.ok = item(3) == Py_True;
        auto* refs = item(8);
        if (!PyTuple_CheckExact(refs))
            return {};
        result.snapshot_refs.reserve(PyTuple_GET_SIZE(refs));
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(refs); ++i) {
            auto* row = PyTuple_GET_ITEM(refs, i);
            if (!PyTuple_CheckExact(row) || PyTuple_GET_SIZE(row) != 6)
                return {};
            ir::SnapshotRef ref;
            auto size = history_py_detail::integer(PyTuple_GET_ITEM(row, 3));
            if (!size || !text(PyTuple_GET_ITEM(row, 0), ref.snapshot_id) ||
                !text(PyTuple_GET_ITEM(row, 1), ref.path) ||
                !text(PyTuple_GET_ITEM(row, 2), ref.digest) ||
                !text(PyTuple_GET_ITEM(row, 4), ref.origin_call_id) ||
                !text(PyTuple_GET_ITEM(row, 5), ref.coverage))
                return {};
            ref.size_bytes = *size;
            result.snapshot_refs.emplace_back(std::move(ref));
        }
        if (item(9) != Py_None) {
            auto effect = history_py_detail::integer(item(9));
            if (!effect || *effect > static_cast<unsigned>(ir::Effect::unknown))
                return {};
            result.effect = static_cast<ir::Effect>(*effect);
        }
        if (item(10) != Py_None) {
            auto hint = converter<history::ToolSuccessHint>::from(ctx, item(10));
            if (!hint)
                return {};
            input.hint = std::move(*hint);
        }
        return input;
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::ToolContexts> {
    static optional<::pal::native_v1::history::ToolContexts> from(context_t& ctx, PyObject* value) {
        using namespace ::pal::native_v1;
        if (!PyTuple_CheckExact(value) || PyTuple_GET_SIZE(value) != 2)
            return {};
        auto accepted = converter<ir::ResponseRef>::from(ctx, PyTuple_GET_ITEM(value, 0));
        auto* groups = PyTuple_GET_ITEM(value, 1);
        if (!accepted || !PyTuple_CheckExact(groups))
            return {};
        history::ToolContexts input{std::move(*accepted), {}};
        input.groups.reserve(PyTuple_GET_SIZE(groups));
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(groups); ++i) {
            auto* group = PyTuple_GET_ITEM(groups, i);
            if (!PyTuple_CheckExact(group))
                return {};
            auto& bodies = input.groups.emplace_back();
            bodies.reserve(PyTuple_GET_SIZE(group));
            for (Py_ssize_t j = 0; j < PyTuple_GET_SIZE(group); ++j) {
                auto* body = PyTuple_GET_ITEM(group, j);
                if (!PyTuple_CheckExact(body) || PyTuple_GET_SIZE(body) != 4)
                    return {};
                auto content = converter<std::string>::from(ctx, PyTuple_GET_ITEM(body, 0));
                auto kind = converter<std::string>::from(ctx, PyTuple_GET_ITEM(body, 1));
                auto metadata = converter<std::string>::from(ctx, PyTuple_GET_ITEM(body, 2));
                auto artifacts = catalog_py_detail::strings(ctx, PyTuple_GET_ITEM(body, 3));
                if (!content || !kind || !metadata || !artifacts)
                    return {};
                bodies.push_back(history::ToolContextBody{std::move(*content), std::move(*kind),
                                                          std::move(*metadata),
                                                          std::move(*artifacts)});
            }
        }
        return input;
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::SubmissionFence> {
    static optional<::pal::native_v1::history::SubmissionFence> from(context_t& ctx,
                                                                     PyObject* value) {
        if (!PyTuple_CheckExact(value) || PyTuple_GET_SIZE(value) != 5)
            return {};
        auto incarnation = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 0));
        auto cut = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 1));
        auto revision = history_py_detail::integer(PyTuple_GET_ITEM(value, 2));
        auto whole = history_py_detail::integer(PyTuple_GET_ITEM(value, 3));
        auto intra = history_py_detail::integer(PyTuple_GET_ITEM(value, 4));
        if (!incarnation || !cut || !revision || !whole || !intra)
            return {};
        return optional<::pal::native_v1::history::SubmissionFence>(
            {std::move(*incarnation), std::move(*cut), *revision, {*whole, *intra}});
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::SubmissionIds> {
    static optional<::pal::native_v1::history::SubmissionIds> from(context_t& ctx,
                                                                   PyObject* value) {
        if (!PyTuple_CheckExact(value))
            return {};
        ::pal::native_v1::history::SubmissionIds ids;
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(value); ++i) {
            auto id = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, i));
            if (!id)
                return {};
            ids.values.insert(std::move(*id));
        }
        return optional<::pal::native_v1::history::SubmissionIds>(std::move(ids));
    }
};
namespace table_py_detail {
inline constexpr char submission_capsule[] = "pal.native.history_submission.v1";
using SubmissionPin = ::pal::native_v1::history::SubmissionPin;
inline void destroy_submission(PyObject* capsule) noexcept {
    auto* pin = static_cast<SubmissionPin*>(PyCapsule_GetPointer(capsule, submission_capsule));
    if (pin)
        delete pin;
    else
        PyErr_Clear();
}
}
template <> struct py_backend::converter<::pal::native_v1::history::SubmissionPin> {
    static optional<::pal::native_v1::history::SubmissionPin> from(context_t&, PyObject* value) {
        using namespace table_py_detail;
        if (!PyCapsule_IsValid(value, submission_capsule))
            return {};
        auto* pin = static_cast<SubmissionPin*>(PyCapsule_GetPointer(value, submission_capsule));
        if (!pin || !pin->value)
            return {};
        return *pin;
    }
    static PyObject* to(context_t&, ::pal::native_v1::history::SubmissionPin value) {
        using namespace table_py_detail;
        if (!value.value)
            return Py_NewRef(Py_None);
        auto pin =
            std::unique_ptr<SubmissionPin>(new (std::nothrow) SubmissionPin(std::move(value)));
        if (!pin)
            return PyErr_NoMemory();
        auto* out = PyCapsule_New(pin.get(), submission_capsule, destroy_submission);
        if (out)
            (void)pin.release();
        return out;
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::TablePosition> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::history::TablePosition const& value) {
        return history_py_detail::checked(
            Py_BuildValue("(iNNN)", static_cast<int>(value.outcome.code),
                          table_py_detail::diagnostic(ctx, value.outcome),
                          table_py_detail::number(value.position.whole),
                          table_py_detail::number(value.position.intra)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::TableSubmissionCandidates> {
    static PyObject* to(context_t& ctx,
                        ::pal::native_v1::history::TableSubmissionCandidates const& value) {
        py_backend::object_ref ids(history_py_detail::checked(PyTuple_New(value.ids.size())),
                                   py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < value.ids.size(); ++i)
            PyTuple_SET_ITEM(
                ids.get(), i,
                history_py_detail::checked(converter<std::string>::to(ctx, value.ids[i])));
        return history_py_detail::checked(
            Py_BuildValue("(iNNN)", static_cast<int>(value.outcome.code),
                          table_py_detail::diagnostic(ctx, value.outcome),
                          table_py_detail::number(value.epoch.value), ids.release()));
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::TableSubmission> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::history::TableSubmission const& value) {
        using namespace ::pal::native_v1::history;
        using namespace table_py_detail;
        auto const* proof = value.pin.value.get();
        auto count = proof ? proof->required.values.size() : 0;
        py_backend::object_ref ids(history_py_detail::checked(PyTuple_New(count)),
                                   py_backend::ref_policy::owned);
        if (proof) {
            std::size_t i = 0;
            for (auto const& id : proof->required.values)
                PyTuple_SET_ITEM(ids.get(), i++,
                                 history_py_detail::checked(converter<std::string>::to(ctx, id)));
        }
        return history_py_detail::checked(Py_BuildValue(
            "(iNNNNNN)", static_cast<int>(value.outcome.code), diagnostic(ctx, value.outcome),
            number(proof ? proof->target.whole : 0), number(proof ? proof->target.intra : 0),
            number(proof ? proof->count : 0), ids.release(),
            history_py_detail::checked(converter<SubmissionPin>::to(ctx, value.pin))));
    }
};
namespace frozen_span_py_detail {
inline constexpr char span_name[] = "pal.native.frozen_span.v2";
inline constexpr char diagnostic_right_name[] = "pal.native.diagnostic_right.v1";
inline constexpr char successor_name[] = "pal.native.compact_successor.v1";
inline constexpr char draft_name[] = "pal.native.frozen_stamp_draft.v1";
template <class Pin, const char* Name> struct Capsule {
    static void destroy(PyObject* value) noexcept {
        auto* pin = static_cast<Pin*>(PyCapsule_GetPointer(value, Name));
        if (pin)
            delete pin;
        else
            PyErr_Clear();
    }
    static optional<Pin> from(py_backend::context_t&, PyObject* value) {
        if (!PyCapsule_IsValid(value, Name))
            return {};
        auto* pin = static_cast<Pin*>(PyCapsule_GetPointer(value, Name));
        if (!pin || !pin->value)
            return {};
        return *pin;
    }
    static PyObject* to(py_backend::context_t&, Pin value) {
        if (!value.value)
            return Py_NewRef(Py_None);
        auto pin = std::unique_ptr<Pin>(new (std::nothrow) Pin(std::move(value)));
        if (!pin)
            return PyErr_NoMemory();
        auto* capsule = PyCapsule_New(pin.get(), Name, destroy);
        if (capsule)
            (void)pin.release();
        return capsule;
    }
};
}
template <>
struct py_backend::converter<::pal::native_v1::history::DiagnosticRightPin>
    : frozen_span_py_detail::Capsule<::pal::native_v1::history::DiagnosticRightPin,
                                     frozen_span_py_detail::diagnostic_right_name> {};
template <> struct py_backend::converter<::pal::native_v1::history::TableDiagnosticRight> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::history::TableDiagnosticRight value) {
        return history_py_detail::checked(Py_BuildValue(
            "(iNN)", static_cast<int>(value.outcome.code),
            table_py_detail::diagnostic(ctx, value.outcome),
            history_py_detail::checked(converter<::pal::native_v1::history::DiagnosticRightPin>::to(
                ctx, std::move(value.pin)))));
    }
};
template <>
struct py_backend::converter<::pal::native_v1::history::FrozenSpanPin>
    : frozen_span_py_detail::Capsule<::pal::native_v1::history::FrozenSpanPin,
                                     frozen_span_py_detail::span_name> {};
template <>
struct py_backend::converter<::pal::native_v1::history::FrozenDraftPin>
    : frozen_span_py_detail::Capsule<::pal::native_v1::history::FrozenDraftPin,
                                     frozen_span_py_detail::draft_name> {};
template <> struct py_backend::converter<::pal::native_v1::history::MessageDigests> {
    static optional<::pal::native_v1::history::MessageDigests> from(context_t& ctx,
                                                                    PyObject* value) {
        using namespace ::pal::native_v1::history;
        auto values = table_py_detail::route_strings(ctx, value);
        if (!values)
            return {};
        return optional<MessageDigests>({std::move(*values)});
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::BorrowedTurnTokens> {
    static optional<::pal::native_v1::history::BorrowedTurnTokens> from(context_t&,
                                                                        PyObject* value) {
        using namespace ::pal::native_v1::history;
        if (!PyTuple_CheckExact(value))
            return {};
        BorrowedTurnTokens borrowed;
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(value); ++i) {
            auto token = history_py_detail::integer(PyTuple_GET_ITEM(value, i));
            if (!token || !*token)
                return {};
            borrowed.values.insert(*token);
        }
        return optional<BorrowedTurnTokens>(std::move(borrowed));
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::TableFrozenSource> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::history::TableFrozenSource value) {
        using namespace ::pal::native_v1::history;
        py_backend::object_ref row(history_py_detail::checked(PyTuple_New(5)),
                                   py_backend::ref_policy::owned);
        PyTuple_SET_ITEM(
            row.get(), 0,
            history_py_detail::checked(PyLong_FromLong(static_cast<int>(value.outcome.code))));
        PyTuple_SET_ITEM(
            row.get(), 1,
            history_py_detail::checked(table_py_detail::diagnostic(ctx, value.outcome)));
        PyTuple_SET_ITEM(
            row.get(), 2,
            history_py_detail::checked(converter<std::string>::to(ctx, value.pin.stamp)));
        PyTuple_SET_ITEM(row.get(), 3, PyBool_FromLong(value.summary_only));
        PyTuple_SET_ITEM(
            row.get(), 4,
            history_py_detail::checked(converter<FrozenSpanPin>::to(ctx, std::move(value.pin))));
        return row.release();
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::TableMixedSource> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::history::TableMixedSource value) {
        using namespace ::pal::native_v1::history;
        // Each successfully constructed child immediately has an owning tuple slot.
        py_backend::object_ref row(history_py_detail::checked(PyTuple_New(5)),
                                   py_backend::ref_policy::owned);
        PyTuple_SET_ITEM(row.get(), 0,
                         history_py_detail::checked(
                             converter<TableFrozenSource>::to(ctx, std::move(value.source))));
        PyTuple_SET_ITEM(
            row.get(), 1,
            history_py_detail::checked(converter<FrozenDraftPin>::to(ctx, std::move(value.draft))));
        py_backend::object_ref spellings(
            history_py_detail::checked(PyTuple_New(value.spellings.size())),
            py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < value.spellings.size(); ++i) {
            auto const& item = value.spellings[i];
            PyObject* wire;
            if (auto* payload = std::get_if<std::string>(&item))
                wire = converter<std::string>::to(ctx, *payload);
            else {
                auto const& turn = std::get<BorrowedFrozenTurn>(item);
                wire = Py_BuildValue(
                    "(KNKK)", static_cast<unsigned long long>(turn.position),
                    history_py_detail::checked(converter<std::string>::to(ctx, turn.id)),
                    static_cast<unsigned long long>(turn.token),
                    static_cast<unsigned long long>(turn.count));
            }
            PyTuple_SET_ITEM(spellings.get(), i, history_py_detail::checked(wire));
        }
        PyTuple_SET_ITEM(row.get(), 2, spellings.release());
        PyTuple_SET_ITEM(row.get(), 3, PyBool_FromLong(value.facts.native_window));
        PyTuple_SET_ITEM(row.get(), 4, table_py_detail::replay_bindings(ctx, value.facts));
        return row.release();
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::TableFrozenSpan> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::history::TableFrozenSpan value) {
        return history_py_detail::checked(Py_BuildValue(
            "(iNN)", static_cast<int>(value.outcome.code),
            table_py_detail::diagnostic(ctx, value.outcome),
            history_py_detail::checked(converter<::pal::native_v1::history::FrozenSpanPin>::to(
                ctx, std::move(value.pin)))));
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::TableOutcome> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::history::TableOutcome const& o) {
        return history_py_detail::checked(
            Py_BuildValue("(iN)", static_cast<int>(o.code), table_py_detail::diagnostic(ctx, o)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::TableContext> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::history::TableContext const& r) {
        auto proxy = [&](std::string const& value) {
            return history_py_detail::checked(converter<std::string>::to(ctx, value));
        };
        py_backend::object_ref positions(
            history_py_detail::checked(PyTuple_New(r.facts.messages.size())),
            py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < r.facts.messages.size(); ++i) {
            auto const& item = r.facts.messages[i];
            PyTuple_SET_ITEM(positions.get(), i,
                             history_py_detail::checked(Py_BuildValue(
                                 "(NN)", proxy(item.id), table_py_detail::number(item.position))));
        }
        py_backend::object_ref results(
            history_py_detail::checked(PyTuple_New(r.facts.results.size())),
            py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < r.facts.results.size(); ++i) {
            auto const& item = r.facts.results[i];
            PyTuple_SET_ITEM(results.get(), i,
                             history_py_detail::checked(
                                 Py_BuildValue("(NN)", proxy(item.call), proxy(item.message))));
        }
        py_backend::object_ref coverage(
            history_py_detail::checked(PyTuple_New(r.facts.coverage.size())),
            py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < r.facts.coverage.size(); ++i) {
            auto const& item = r.facts.coverage[i];
            PyTuple_SET_ITEM(
                coverage.get(), i,
                history_py_detail::checked(Py_BuildValue("(NNN)", proxy(item.name_space),
                                                         proxy(item.key), proxy(item.proof))));
        }
        return history_py_detail::checked(Py_BuildValue("(iNNNN)", static_cast<int>(r.outcome.code),
                                                        table_py_detail::diagnostic(ctx, r.outcome),
                                                        positions.release(), results.release(),
                                                        coverage.release()));
    }
};
namespace table_py_detail {
inline constexpr char selection_capsule[] = "pal.native.history_selection.v1";
using SelectionPin = ::pal::native_v1::history::TableSelectionPin;
inline void destroy_selection(PyObject* capsule) noexcept {
    auto* pin = static_cast<SelectionPin*>(PyCapsule_GetPointer(capsule, selection_capsule));
    if (pin)
        delete pin;
    else
        PyErr_Clear();
}
}
template <> struct py_backend::converter<::pal::native_v1::history::TableSelectionPin> {
    static optional<::pal::native_v1::history::TableSelectionPin> from(context_t&,
                                                                       PyObject* value) {
        using namespace table_py_detail;
        if (!PyCapsule_IsValid(value, selection_capsule))
            return {};
        auto* pin = static_cast<SelectionPin*>(PyCapsule_GetPointer(value, selection_capsule));
        if (!pin || !pin->value)
            return {};
        return *pin;
    }
    static PyObject* to(context_t&, ::pal::native_v1::history::TableSelectionPin value) {
        using namespace table_py_detail;
        if (!value.value)
            return Py_NewRef(Py_None);
        auto pin = std::unique_ptr<SelectionPin>(new (std::nothrow) SelectionPin(std::move(value)));
        if (!pin)
            return PyErr_NoMemory();
        auto* out = PyCapsule_New(pin.get(), selection_capsule, destroy_selection);
        if (out)
            (void)pin.release();
        return out;
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::PromptPlanInput> {
    static optional<::pal::native_v1::history::PromptPlanInput> from(context_t& ctx,
                                                                     PyObject* value) {
        using namespace ::pal::native_v1::history;
        if (!PyTuple_CheckExact(value) || PyTuple_GET_SIZE(value) != 7)
            return {};
        auto boundary = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 0));
        auto epoch = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 1));
        auto* stable = PyTuple_GET_ITEM(value, 2);
        auto* candidates = PyTuple_GET_ITEM(value, 3);
        auto* checklist = PyTuple_GET_ITEM(value, 4);
        auto* settled = PyTuple_GET_ITEM(value, 5);
        auto portable = converter<TurnInputs>::from(ctx, PyTuple_GET_ITEM(value, 6));
        if (!boundary || !epoch || !stable || !PyTuple_CheckExact(candidates) ||
            !PyTuple_CheckExact(settled) || !portable)
            return {};
        PromptPlanInput out;
        out.request.boundary = std::move(*boundary);
        out.request.epoch = std::move(*epoch);
        if (PyTuple_Check(stable)) {
            if (PyTuple_GET_SIZE(stable) != 3)
                return {};
            auto incarnation = converter<std::string>::from(ctx, PyTuple_GET_ITEM(stable, 0));
            auto generation = history_py_detail::integer(PyTuple_GET_ITEM(stable, 1)),
                 token = history_py_detail::integer(PyTuple_GET_ITEM(stable, 2));
            if (!incarnation || !generation || !token || !*token)
                return {};
            out.legacy = LegacyPrefixToken{std::move(*incarnation), *generation, *token};
        } else {
            auto payload = converter<std::string>::from(ctx, stable);
            if (!payload)
                return {};
            out.stable_payload = std::move(*payload);
        }
        out.portable_evidence = std::move(*portable);
        out.request.candidates.reserve(PyTuple_GET_SIZE(candidates));
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(candidates); ++i) {
            auto* row = PyTuple_GET_ITEM(candidates, i);
            if (!PyTuple_CheckExact(row) || PyTuple_GET_SIZE(row) != 14)
                return {};
            auto kind = history_py_detail::integer(PyTuple_GET_ITEM(row, 0));
            auto key = converter<std::string>::from(ctx, PyTuple_GET_ITEM(row, 1));
            auto role = converter<std::string>::from(ctx, PyTuple_GET_ITEM(row, 2));
            auto title = converter<std::string>::from(ctx, PyTuple_GET_ITEM(row, 3));
            auto coverage = converter<std::string>::from(ctx, PyTuple_GET_ITEM(row, 4));
            auto content = converter<std::string>::from(ctx, PyTuple_GET_ITEM(row, 5));
            auto* withdrawn = PyTuple_GET_ITEM(row, 6);
            auto* instruction = PyTuple_GET_ITEM(row, 7);
            auto* revision = PyTuple_GET_ITEM(row, 8);
            auto* semantic_value = PyTuple_GET_ITEM(row, 9);
            auto semantic_source = prompt_context::SemanticSource::authored_json;
            std::string semantic;
            if (semantic_value == Py_None)
                semantic_source = prompt_context::SemanticSource::canonical_text;
            else {
                auto authored = converter<std::string>::from(ctx, semantic_value);
                if (!authored)
                    return {};
                semantic = std::move(*authored);
            }
            auto body = converter<std::string>::from(ctx, PyTuple_GET_ITEM(row, 10));
            auto event_id = converter<std::string>::from(ctx, PyTuple_GET_ITEM(row, 11));
            auto event_key = converter<std::string>::from(ctx, PyTuple_GET_ITEM(row, 12));
            auto* body_parts = PyTuple_GET_ITEM(row, 13);
            if (!kind || (*kind != 1 && *kind != 2) || !key || !role ||
                (*role != "user" && *role != "developer") || !title || !coverage || !content ||
                !PyBool_Check(withdrawn) || !PyBool_Check(instruction) || !body || !event_id ||
                !event_key)
                return {};
            std::optional<std::uint64_t> source_revision;
            if (revision != Py_None) {
                auto number = history_py_detail::integer(revision);
                if (!number)
                    return {};
                source_revision = *number;
            }
            ::pal::native_v1::history::prompt_context::Candidate authored{
                *kind == 1 ? prompt_context::Kind::state : prompt_context::Kind::event,
                std::move(*key),
                *role == "user" ? ::pal::native_v1::ir::Role::user
                                : ::pal::native_v1::ir::Role::developer,
                std::move(*title),
                std::move(*coverage),
                std::move(*content),
                withdrawn == Py_True,
                instruction == Py_True,
                source_revision,
                std::move(semantic),
                std::move(*body),
                std::move(*event_id),
                std::move(*event_key),
                {},
                semantic_source};
            if (!authored.body.empty() &&
                (PyTuple_GET_SIZE(body_parts) ||
                 semantic_source == prompt_context::SemanticSource::canonical_text))
                return {};
            authored.body_parts.reserve(PyTuple_GET_SIZE(body_parts));
            for (Py_ssize_t part_index = 0; part_index < PyTuple_GET_SIZE(body_parts);
                 ++part_index) {
                auto* part = PyTuple_GET_ITEM(body_parts, part_index);
                if (!PyTuple_CheckExact(part) || PyTuple_GET_SIZE(part) != 3)
                    return {};
                auto tag = history_py_detail::integer(PyTuple_GET_ITEM(part, 0));
                auto source = converter<std::string>::from(ctx, PyTuple_GET_ITEM(part, 1));
                auto* media = PyTuple_GET_ITEM(part, 2);
                if (!tag || !source || source->empty())
                    return {};
                if (*tag == 1 && media == Py_None)
                    authored.body_parts.emplace_back(
                        ::pal::native_v1::ir::Text{std::move(*source)});
                else if (*tag == 2 &&
                         semantic_source == prompt_context::SemanticSource::authored_json) {
                    std::optional<std::string> media_type;
                    if (media != Py_None) {
                        auto value = converter<std::string>::from(ctx, media);
                        if (!value || value->empty())
                            return {};
                        media_type = std::move(*value);
                    }
                    authored.body_parts.emplace_back(
                        ::pal::native_v1::ir::Image{std::move(*source), std::move(media_type)});
                } else
                    return {};
            }
            out.request.candidates.push_back(std::move(authored));
        }
        if (checklist != Py_None) {
            if (!PyTuple_CheckExact(checklist) || PyTuple_GET_SIZE(checklist) != 2 ||
                !PyBool_Check(PyTuple_GET_ITEM(checklist, 0)) ||
                !PyTuple_CheckExact(PyTuple_GET_ITEM(checklist, 1)))
                return {};
            auto* remaining = PyTuple_GET_ITEM(checklist, 1);
            prompt_context::Checklist item;
            item.active = PyTuple_GET_ITEM(checklist, 0) == Py_True;
            item.remaining.reserve(PyTuple_GET_SIZE(remaining));
            for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(remaining); ++i) {
                auto step = converter<std::string>::from(ctx, PyTuple_GET_ITEM(remaining, i));
                if (!step)
                    return {};
                item.remaining.push_back(std::move(*step));
            }
            out.request.checklist = std::move(item);
        }
        out.settled.reserve(PyTuple_GET_SIZE(settled));
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(settled); ++i) {
            auto pin = converter<TableSelectionPin>::from(ctx, PyTuple_GET_ITEM(settled, i));
            if (!pin)
                return {};
            out.settled.push_back(std::move(*pin));
        }
        return out;
    }
};
namespace table_py_detail {
inline constexpr char record_rollback_capsule[] = "pal.native.record_rollback.v1";
using RecordRollbackPin = ::pal::native_v1::history::RecordRollbackPin;
inline void destroy_record_rollback(PyObject* capsule) noexcept {
    auto* pin =
        static_cast<RecordRollbackPin*>(PyCapsule_GetPointer(capsule, record_rollback_capsule));
    if (pin)
        delete pin;
    else
        PyErr_Clear();
}
}
template <> struct py_backend::converter<::pal::native_v1::history::RecordRollbackPin> {
    static optional<::pal::native_v1::history::RecordRollbackPin> from(context_t&,
                                                                       PyObject* value) {
        using namespace table_py_detail;
        if (!PyCapsule_IsValid(value, record_rollback_capsule))
            return {};
        auto* pin =
            static_cast<RecordRollbackPin*>(PyCapsule_GetPointer(value, record_rollback_capsule));
        if (!pin || !pin->value)
            return {};
        return *pin;
    }
    static PyObject* to(context_t&, ::pal::native_v1::history::RecordRollbackPin value) {
        using namespace table_py_detail;
        if (!value.value)
            return Py_NewRef(Py_None);
        auto pin = std::unique_ptr<RecordRollbackPin>(new (std::nothrow)
                                                          RecordRollbackPin(std::move(value)));
        if (!pin)
            return PyErr_NoMemory();
        auto* out = PyCapsule_New(pin.get(), record_rollback_capsule, destroy_record_rollback);
        if (out)
            (void)pin.release();
        return out;
    }
};
namespace table_py_detail {
inline constexpr char tool_rollback_capsule[] = "pal.native.tool_rollback.v1";
using ToolRollbackPin = ::pal::native_v1::history::ToolRollbackPin;
inline void destroy_tool_rollback(PyObject* capsule) noexcept {
    auto* pin = static_cast<ToolRollbackPin*>(PyCapsule_GetPointer(capsule, tool_rollback_capsule));
    if (pin)
        delete pin;
    else
        PyErr_Clear();
}
}
template <> struct py_backend::converter<::pal::native_v1::history::ToolRollbackPin> {
    static optional<::pal::native_v1::history::ToolRollbackPin> from(context_t&, PyObject* value) {
        using namespace table_py_detail;
        if (!PyCapsule_IsValid(value, tool_rollback_capsule))
            return {};
        auto* pin =
            static_cast<ToolRollbackPin*>(PyCapsule_GetPointer(value, tool_rollback_capsule));
        if (!pin || !pin->value)
            return {};
        return *pin;
    }
    static PyObject* to(context_t&, ::pal::native_v1::history::ToolRollbackPin value) {
        using namespace table_py_detail;
        if (!value.value)
            return Py_NewRef(Py_None);
        auto pin =
            std::unique_ptr<ToolRollbackPin>(new (std::nothrow) ToolRollbackPin(std::move(value)));
        if (!pin)
            return PyErr_NoMemory();
        auto* out = PyCapsule_New(pin.get(), tool_rollback_capsule, destroy_tool_rollback);
        if (out)
            (void)pin.release();
        return out;
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::TableActiveRecord> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::history::TableActiveRecord const& r) {
        using namespace table_py_detail;
        py_backend::object_ref out(history_py_detail::checked(PyTuple_New(13)),
                                   py_backend::ref_policy::owned);
        PyTuple_SET_ITEM(
            out.get(), 0,
            history_py_detail::checked(PyLong_FromLong(static_cast<int>(r.outcome.code))));
        PyTuple_SET_ITEM(out.get(), 1, diagnostic(ctx, r.outcome));
        PyTuple_SET_ITEM(out.get(), 2, number(r.token.value));
        PyTuple_SET_ITEM(out.get(), 3, number(r.revision));
        if (auto text = std::get_if<std::string>(&r.metadata))
            PyTuple_SET_ITEM(out.get(), 4,
                             history_py_detail::checked(converter<std::string>::to(ctx, *text)));
        else {
            auto facts =
                std::get<::pal::native_v1::history::TableActiveRecord::MetadataFacts>(r.metadata);
            PyTuple_SET_ITEM(out.get(), 4,
                             history_py_detail::checked(
                                 Py_BuildValue("(OO)", facts.has_effort ? Py_True : Py_False,
                                               facts.runtime_sources
                                                   ? (*facts.runtime_sources ? Py_True : Py_False)
                                                   : Py_None)));
        }
        PyTuple_SET_ITEM(out.get(), 5,
                         r.last_role ? PyLong_FromLong(static_cast<int>(*r.last_role))
                                     : Py_NewRef(Py_None));
        PyTuple_SET_ITEM(out.get(), 6, catalog_py_detail::strings_to(ctx, r.raw_ids));
        PyTuple_SET_ITEM(out.get(), 7, catalog_py_detail::strings_to(ctx, r.excludable));
        py_backend::object_ref results(
            history_py_detail::checked(PyTuple_New(r.result_positions.size())),
            py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < r.result_positions.size(); ++i)
            PyTuple_SET_ITEM(results.get(), i, number(r.result_positions[i]));
        PyTuple_SET_ITEM(out.get(), 8, results.release());
        PyTuple_SET_ITEM(out.get(), 9,
                         history_py_detail::checked(converter<TableContext>::to(ctx, r.context)));
        auto named = [&](auto const& entries) {
            py_backend::object_ref values(history_py_detail::checked(PyTuple_New(entries.size())),
                                          py_backend::ref_policy::owned);
            for (std::size_t i = 0; i < entries.size(); ++i)
                PyTuple_SET_ITEM(values.get(), i,
                                 history_py_detail::checked(Py_BuildValue(
                                     "(NN)",
                                     history_py_detail::checked(
                                         converter<std::string>::to(ctx, entries[i].name)),
                                     number(entries[i].position))));
            return values.release();
        };
        PyTuple_SET_ITEM(out.get(), 10, named(r.context.facts.tool_names));
        PyTuple_SET_ITEM(out.get(), 11, named(r.context.facts.history_facts));
        PyTuple_SET_ITEM(out.get(), 12,
                         history_py_detail::checked(converter<TableSelectionPin>::to(ctx, r.raw)));
        return out.release();
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::TableActiveProjection> {
    static PyObject* to(context_t& ctx,
                        ::pal::native_v1::history::TableActiveProjection const& value) {
        return history_py_detail::checked(Py_BuildValue(
            "(NN)", table_py_detail::projection(ctx, value.batch, true, value.active),
            converter<::pal::native_v1::history::TableSelectionPin>::to(ctx, value.raw)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::TableControlSelection> {
    static PyObject* to(context_t& ctx,
                        ::pal::native_v1::history::TableControlSelection const& value) {
        return history_py_detail::checked(
            Py_BuildValue("(iNNN)", static_cast<int>(value.outcome.code),
                          table_py_detail::diagnostic(ctx, value.outcome),
                          PyBool_FromLong(value.handoff), PyBool_FromLong(value.unbound_opaque)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::TableControlAdjustment> {
    static PyObject* to(context_t& ctx,
                        ::pal::native_v1::history::TableControlAdjustment const& value) {
        using namespace ::pal::native_v1;
        py_backend::object_ref batch(table_py_detail::projection(ctx, value.batch, true),
                                     py_backend::ref_policy::owned);
        py_backend::object_ref raw(converter<ir::MessageBatch>::to(ctx, value.raw),
                                   py_backend::ref_policy::owned);
        py_backend::object_ref series(converter<ir::BatchSeries>::to(ctx, value.series),
                                      py_backend::ref_policy::owned);
        auto const& facts = value.facts;
        py_backend::object_ref summary(
            history_py_detail::checked(Py_BuildValue(
                "(NNNNNN)", PyBool_FromLong(facts.image), PyBool_FromLong(facts.native_window),
                PyBool_FromLong(facts.unbound_reasoning), PyBool_FromLong(facts.effort_update),
                table_py_detail::replay_bindings(ctx, facts),
                PyBool_FromLong(facts.scoped_instruction))),
            py_backend::ref_policy::owned);
        if (!batch.get() || !raw.get() || !series.get() || !summary.get())
            return nullptr;
        return history_py_detail::checked(
            Py_BuildValue("(NNNNNNNN)", PyLong_FromSize_t(value.batch_index),
                          PyLong_FromSize_t(value.absolute_offset), PyBool_FromLong(value.inserted),
                          batch.release(), raw.release(), series.release(), summary.release(),
                          PyLong_FromSize_t(value.message_count)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::TableControlProjection> {
    static PyObject* to(context_t& ctx,
                        ::pal::native_v1::history::TableControlProjection const& value) {
        using namespace ::pal::native_v1::history;
        py_backend::object_ref seed(
            value.seed ? converter<TableSeedProjection>::to(ctx, *value.seed) : Py_NewRef(Py_None),
            py_backend::ref_policy::owned);
        py_backend::object_ref adjustment(
            value.adjustment ? converter<TableControlAdjustment>::to(ctx, *value.adjustment)
                             : Py_NewRef(Py_None),
            py_backend::ref_policy::owned);
        if (!seed.get() || !adjustment.get())
            return nullptr;
        return history_py_detail::checked(Py_BuildValue(
            "(iNNNNN)", static_cast<int>(value.outcome.code),
            table_py_detail::diagnostic(ctx, value.outcome), PyBool_FromLong(value.handoff),
            PyBool_FromLong(value.unbound_opaque), seed.release(), adjustment.release()));
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::TableSelection> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::history::TableSelection const& value) {
        using namespace ::pal::native_v1::history;
        py_backend::object_ref rows(history_py_detail::checked(PyTuple_New(value.records.size())),
                                    py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < value.records.size(); ++i) {
            auto const& record = value.records[i];
            py_backend::object_ref row(history_py_detail::checked(PyTuple_New(6)),
                                       py_backend::ref_policy::owned);
            PyTuple_SET_ITEM(
                row.get(), 0,
                history_py_detail::checked(converter<std::string>::to(ctx, record.id)));
            PyTuple_SET_ITEM(row.get(), 1,
                             history_py_detail::checked(
                                 table_py_detail::projection(ctx, record.projection, true)));
            PyTuple_SET_ITEM(
                row.get(), 2,
                history_py_detail::checked(converter<TableContext>::to(ctx, record.context)));
            PyTuple_SET_ITEM(
                row.get(), 3,
                history_py_detail::checked(converter<TableSelectionPin>::to(ctx, record.raw)));
            auto named = [&](auto const& facts) {
                py_backend::object_ref values(history_py_detail::checked(PyTuple_New(facts.size())),
                                              py_backend::ref_policy::owned);
                for (std::size_t j = 0; j < facts.size(); ++j) {
                    PyTuple_SET_ITEM(values.get(), j,
                                     history_py_detail::checked(Py_BuildValue(
                                         "(NN)",
                                         history_py_detail::checked(
                                             converter<std::string>::to(ctx, facts[j].name)),
                                         table_py_detail::number(facts[j].position))));
                }
                return values.release();
            };
            PyTuple_SET_ITEM(row.get(), 4, named(record.context.facts.tool_names));
            PyTuple_SET_ITEM(row.get(), 5, named(record.context.facts.history_facts));
            PyTuple_SET_ITEM(rows.get(), i, row.release());
        }
        py_backend::object_ref selected(Py_NewRef(Py_None), py_backend::ref_policy::owned);
        if (value.outcome && !value.unchanged) {
            using ::pal::native_v1::ir::BatchSeries;
            auto const& summary = value.summary;
            py_backend::object_ref facts(history_py_detail::checked(Py_BuildValue(
                                             "(NNNNNN)", PyBool_FromLong(summary.image),
                                             PyBool_FromLong(summary.native_window),
                                             PyBool_FromLong(summary.unbound_reasoning),
                                             PyBool_FromLong(summary.effort_update),
                                             table_py_detail::replay_bindings(ctx, summary),
                                             PyBool_FromLong(summary.scoped_instruction))),
                                         py_backend::ref_policy::owned);
            selected = py_backend::object_ref(
                history_py_detail::checked(
                    Py_BuildValue("(NNN)", converter<BatchSeries>::to(ctx, value.series),
                                  facts.release(), table_py_detail::number(value.message_count))),
                py_backend::ref_policy::owned);
        }
        return history_py_detail::checked(
            Py_BuildValue("(iNNNNN)", static_cast<int>(value.outcome.code),
                          table_py_detail::diagnostic(ctx, value.outcome),
                          table_py_detail::number(value.token.value),
                          PyBool_FromLong(value.unchanged), rows.release(), selected.release()));
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::TableRoundSafety> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::history::TableRoundSafety const& r) {
        return history_py_detail::checked(Py_BuildValue(
            "(iNiN)", static_cast<int>(r.outcome.code), table_py_detail::diagnostic(ctx, r.outcome),
            static_cast<int>(r.evidence.code),
            catalog_py_detail::strings_to(ctx, r.evidence.unpaired)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::CompactInputView> {
    static optional<::pal::native_v1::history::CompactInputView> from(context_t& ctx,
                                                                      PyObject* value) {
        if (auto input = converter<::pal::native_v1::ir::FrozenInput>::from(ctx, value))
            return ::pal::native_v1::history::CompactInputView(std::move(*input));
        if (auto active = converter<::pal::native_v1::ir::ActiveInput>::from(ctx, value))
            return ::pal::native_v1::history::CompactInputView(active->pin());
        if (auto batch = converter<::pal::native_v1::ir::MessageBatch>::from(ctx, value))
            return ::pal::native_v1::history::CompactInputView(std::move(*batch));
        return {};
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::warm_suffix::Input> {
    using Input = ::pal::native_v1::history::warm_suffix::Input;
    static optional<Input> from(context_t& ctx, PyObject* value) {
        Input input;
        auto invalid = [] {
            Input bad;
            bad.valid = false;
            return bad;
        };
        if (!PyTuple_CheckExact(value) || PyTuple_GET_SIZE(value) != 5)
            return invalid();
        auto* batches = PyTuple_GET_ITEM(value, 0);
        if (!PyTuple_CheckExact(batches))
            return invalid();
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(batches); ++i) {
            auto batch = converter<::pal::native_v1::history::CompactInputView>::from(
                ctx, PyTuple_GET_ITEM(batches, i));
            if (!batch)
                return invalid();
            input.batches.push_back(std::move(*batch));
        }
        auto* left = PyTuple_GET_ITEM(value, 1);
        auto* prefix = PyTuple_GET_ITEM(value, 2);
        if (left != Py_None) {
            auto parsed = table_py_detail::route_strings(ctx, left);
            if (!parsed)
                return invalid();
            input.left = std::move(*parsed);
        }
        if (prefix != Py_None) {
            auto parsed = table_py_detail::route_strings(ctx, prefix);
            if (!parsed)
                return invalid();
            input.prefix = std::move(*parsed);
        }
        auto anchor = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 3));
        auto source = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 4));
        if (!anchor || !source)
            return invalid();
        input.anchor = std::move(*anchor);
        input.continuity_source = std::move(*source);
        return input;
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::warm_suffix::Receipt> {
    static PyObject* to(context_t&, ::pal::native_v1::history::warm_suffix::Receipt value) {
        py_backend::object_ref rows(history_py_detail::checked(PyTuple_New(value.ranges.size())),
                                    py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < value.ranges.size(); ++i) {
            auto row = value.ranges[i];
            PyTuple_SET_ITEM(rows.get(), i,
                             history_py_detail::checked(
                                 Py_BuildValue("(NNN)", table_py_detail::number(row.batch),
                                               table_py_detail::number(row.first),
                                               table_py_detail::number(row.count))));
        }
        return history_py_detail::checked(
            Py_BuildValue("(iN)", static_cast<int>(value.code), rows.release()));
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::HistoryRanges> {
    static optional<::pal::native_v1::history::HistoryRanges> from(context_t& ctx,
                                                                   PyObject* value) {
        using namespace ::pal::native_v1::history;
        namespace ir = ::pal::native_v1::ir;
        if (!PyTuple_CheckExact(value))
            return {};
        HistoryRanges result;
        result.values.reserve(PyTuple_GET_SIZE(value));
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(value); ++i) {
            auto* row = PyTuple_GET_ITEM(value, i);
            if (!PyTuple_CheckExact(row))
                return {};
            if (PyTuple_GET_SIZE(row) == 2) {
                auto wire = converter<std::string>::from(ctx, PyTuple_GET_ITEM(row, 0));
                auto raw = converter<std::string>::from(ctx, PyTuple_GET_ITEM(row, 1));
                if (!wire || !raw)
                    return {};
                result.values.emplace_back(AuthoredHistoryRange{std::move(*wire), std::move(*raw)});
                continue;
            }
            if (PyTuple_GET_SIZE(row) == 3) {
                auto wire = converter<std::string>::from(ctx, PyTuple_GET_ITEM(row, 0));
                auto raw = converter<std::string>::from(ctx, PyTuple_GET_ITEM(row, 1));
                auto* pins = PyTuple_GET_ITEM(row, 2);
                if (!wire || !raw || !PyTuple_CheckExact(pins) || PyTuple_GET_SIZE(pins) != 3)
                    return {};
                PinnedHistoryMessage message{std::move(*wire), std::move(*raw)};
                auto response = [&](PyObject* value, ir::ResponseRef& out) {
                    if (value == Py_None)
                        return true;
                    auto pin = converter<ir::ResponseRef>::from(ctx, value);
                    if (!pin || !*pin)
                        return false;
                    out = std::move(*pin);
                    return true;
                };
                if (!response(PyTuple_GET_ITEM(pins, 0), message.parts) ||
                    !response(PyTuple_GET_ITEM(pins, 1), message.replay))
                    return {};
                if (auto* value = PyTuple_GET_ITEM(pins, 2); value != Py_None) {
                    auto compact = converter<pal_live::CompactSeedPins>::from(ctx, value);
                    if (!compact || !compact->output.value || message.replay)
                        return {};
                    message.compact = std::move(compact->output);
                    message.prefix = std::move(compact->prefix);
                    message.marker = std::move(compact->marker);
                }
                if (!message.parts && !message.replay && !message.compact.value)
                    return {};
                result.values.emplace_back(std::move(message));
                continue;
            }
            if (PyTuple_GET_SIZE(row) != 5)
                return {};
            auto wire = converter<CompactInputView>::from(ctx, PyTuple_GET_ITEM(row, 0));
            auto raw = converter<CompactInputView>::from(ctx, PyTuple_GET_ITEM(row, 1));
            auto first = history_py_detail::integer(PyTuple_GET_ITEM(row, 2));
            auto count = history_py_detail::integer(PyTuple_GET_ITEM(row, 3));
            auto* region_value = PyTuple_GET_ITEM(row, 4);
            std::optional<ir::Region> region;
            if (region_value != Py_None) {
                // The sole public overlay is the portable warm compact suffix.
                if (!PyUnicode_CheckExact(region_value))
                    return {};
                auto field = converter<std::string>::from(ctx, region_value);
                if (!field || *field != "active_dynamic")
                    return {};
                region = ir::Region::active_dynamic;
            }
            if (!wire || !raw || !first || !count ||
                *first > std::numeric_limits<std::size_t>::max() ||
                *count > std::numeric_limits<std::size_t>::max())
                return {};
            result.values.emplace_back(HistoryRange{std::move(*wire), std::move(*raw),
                                                    static_cast<std::size_t>(*first),
                                                    static_cast<std::size_t>(*count), region});
        }
        return result;
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::FrozenCompactInput> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::history::FrozenCompactInput const& r) {
        py_backend::object_ref ids(
            history_py_detail::checked(catalog_py_detail::strings_to(ctx, r.ids)),
            py_backend::ref_policy::owned);
        auto pin = [&](auto const& value, auto const& active) {
            if (active)
                return history_py_detail::checked(
                    py_backend::converter<::pal::native_v1::ir::ActiveInput>::to(ctx, active));
            return value ? history_py_detail::checked(
                               py_backend::converter<::pal::native_v1::ir::FrozenInput>::to(ctx,
                                                                                            value))
                         : Py_NewRef(Py_None);
        };
        py_backend::object_ref raw(pin(r.raw, r.range_raw), py_backend::ref_policy::owned);
        py_backend::object_ref wire(pin(r.wire, r.range_wire), py_backend::ref_policy::owned);
        auto const& f = r.facts;
        return history_py_detail::checked(Py_BuildValue(
            "(iNNNN(NNNNNN))", static_cast<int>(r.outcome.code),
            table_py_detail::diagnostic(ctx, r.outcome), ids.release(), wire.release(),
            raw.release(), PyBool_FromLong(f.image), PyBool_FromLong(f.native_window),
            PyBool_FromLong(f.unbound_reasoning), PyBool_FromLong(f.effort_update),
            table_py_detail::replay_bindings(ctx, f), PyBool_FromLong(f.scoped_instruction)));
    }
};
template <>
struct py_backend::converter<::pal::native_v1::history::CompactSuccessorPin>
    : frozen_span_py_detail::Capsule<::pal::native_v1::history::CompactSuccessorPin,
                                     frozen_span_py_detail::successor_name> {};
template <> struct py_backend::converter<::pal::native_v1::history::TableCompactSuccessor> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::history::TableCompactSuccessor const& r) {
        using namespace ::pal::native_v1::history;
        FrozenCompactInput failure{r.outcome};
        py_backend::object_ref input(history_py_detail::checked(converter<FrozenCompactInput>::to(
                                         ctx, r.pin.value ? *r.pin.value : failure)),
                                     py_backend::ref_policy::owned);
        py_backend::object_ref pin(
            history_py_detail::checked(converter<CompactSuccessorPin>::to(ctx, r.pin)),
            py_backend::ref_policy::owned);
        return history_py_detail::checked(Py_BuildValue("(NN)", input.release(), pin.release()));
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::TablePreambleBatch> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::history::TablePreambleBatch const& r) {
        auto* batch =
            r.messages
                ? py_backend::converter<::pal::native_v1::ir::MessageBatch>::to(ctx, r.messages)
                : Py_NewRef(Py_None);
        if (!batch)
            return nullptr;
        py_backend::object_ref raw(batch, py_backend::ref_policy::owned);
        auto* wire =
            r.wire ? py_backend::converter<::pal::native_v1::ir::MessageBatch>::to(ctx, r.wire)
                   : Py_NewRef(Py_None);
        if (!wire)
            return nullptr;
        return history_py_detail::checked(Py_BuildValue("(iNNNN)", static_cast<int>(r.outcome.code),
                                                        table_py_detail::diagnostic(ctx, r.outcome),
                                                        raw.release(), wire,
                                                        PyBool_FromLong(r.plain_instruction)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::TablePreamble> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::history::TablePreamble const& r) {
        return history_py_detail::checked(Py_BuildValue(
            "(iNNN)", static_cast<int>(r.outcome.code), table_py_detail::diagnostic(ctx, r.outcome),
            table_py_detail::number(r.token.value),
            py_backend::converter<std::string>::to(ctx, r.payload)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::TableSuccess> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::history::TableSuccess const& r) {
        return history_py_detail::checked(Py_BuildValue("(iNN)", static_cast<int>(r.outcome.code),
                                                        table_py_detail::diagnostic(ctx, r.outcome),
                                                        PyBool_FromLong(r.seen)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::TableLookup> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::history::TableLookup const& r) {
        return history_py_detail::checked(Py_BuildValue(
            "(iNK)", static_cast<int>(r.outcome.code), table_py_detail::diagnostic(ctx, r.outcome),
            static_cast<unsigned long long>(r.token.value)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::RecordRange> {
    static optional<::pal::native_v1::history::RecordRange> from(context_t&, PyObject* value) {
        Py_ssize_t start, stop, step;
        if (!PySlice_Check(value) || PySlice_Unpack(value, &start, &stop, &step) < 0 || step != 1)
            return {};
        return ::pal::native_v1::history::RecordRange{start, stop};
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::CompactReferences> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::history::CompactReferences const& r) {
        py_backend::object_ref out(history_py_detail::checked(PyTuple_New(4)),
                                   py_backend::ref_policy::owned);
        PyTuple_SET_ITEM(out.get(), 0,
                         table_py_detail::number(static_cast<unsigned>(r.outcome.code)));
        PyTuple_SET_ITEM(out.get(), 1, table_py_detail::diagnostic(ctx, r.outcome));
        PyTuple_SET_ITEM(out.get(), 2, catalog_py_detail::strings_to(ctx, r.ids));
        py_backend::object_ref fields(history_py_detail::checked(PyTuple_New(r.legacy.size())),
                                      py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < r.legacy.size(); ++i) {
            auto const& field = r.legacy[i];
            py_backend::object_ref row(history_py_detail::checked(PyTuple_New(2)),
                                       py_backend::ref_policy::owned);
            PyTuple_SET_ITEM(row.get(), 0, table_py_detail::number(field.offset));
            PyTuple_SET_ITEM(
                row.get(), 1,
                history_py_detail::checked(converter<std::string>::to(ctx, field.json)));
            PyTuple_SET_ITEM(fields.get(), i, row.release());
        }
        PyTuple_SET_ITEM(out.get(), 3, fields.release());
        return out.release();
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::ConversationKeys> {
    static optional<::pal::native_v1::history::ConversationKeys> from(context_t& ctx,
                                                                      PyObject* rows) {
        if (!PyTuple_CheckExact(rows))
            return {};
        ::pal::native_v1::history::ConversationKeys keys;
        keys.rows.reserve(PyTuple_GET_SIZE(rows));
        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(rows); ++i) {
            auto row = PyTuple_GET_ITEM(rows, i);
            if (!PyTuple_CheckExact(row) || PyTuple_GET_SIZE(row) != 2)
                return {};
            auto turn = converter<std::string>::from(ctx, PyTuple_GET_ITEM(row, 0));
            auto messages = table_py_detail::route_strings(ctx, PyTuple_GET_ITEM(row, 1));
            if (!turn || !messages)
                return {};
            keys.rows.push_back({std::move(*turn), std::move(*messages)});
        }
        return keys;
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::ConversationMembership> {
    static PyObject* to(context_t& ctx,
                        ::pal::native_v1::history::ConversationMembership const& value) {
        py_backend::object_ref out(history_py_detail::checked(PyTuple_New(3)),
                                   py_backend::ref_policy::owned);
        PyTuple_SET_ITEM(out.get(), 0,
                         table_py_detail::number(static_cast<unsigned>(value.outcome.code)));
        PyTuple_SET_ITEM(out.get(), 1, table_py_detail::diagnostic(ctx, value.outcome));
        PyTuple_SET_ITEM(
            out.get(), 2,
            history_py_detail::checked(PyBytes_FromStringAndSize(
                reinterpret_cast<char const*>(value.present.data()), value.present.size())));
        return out.release();
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::TableIdRange> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::history::TableIdRange const& r) {
        py_backend::object_ref out(history_py_detail::checked(PyTuple_New(4)),
                                   py_backend::ref_policy::owned);
        PyTuple_SET_ITEM(
            out.get(), 0,
            history_py_detail::checked(PyLong_FromLong(static_cast<int>(r.outcome.code))));
        PyTuple_SET_ITEM(out.get(), 1, table_py_detail::diagnostic(ctx, r.outcome));
        PyTuple_SET_ITEM(out.get(), 2, table_py_detail::number(r.total));
        PyTuple_SET_ITEM(out.get(), 3,
                         history_py_detail::checked(catalog_py_detail::strings_to(ctx, r.ids)));
        return out.release();
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::TableBoundaryRead> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::history::TableBoundaryRead const& r) {
        py_backend::object_ref out(history_py_detail::checked(PyTuple_New(3)),
                                   py_backend::ref_policy::owned);
        PyTuple_SET_ITEM(
            out.get(), 0,
            history_py_detail::checked(PyLong_FromLong(static_cast<int>(r.outcome.code))));
        PyTuple_SET_ITEM(out.get(), 1, table_py_detail::diagnostic(ctx, r.outcome));
        PyTuple_SET_ITEM(
            out.get(), 2,
            r.payload ? history_py_detail::checked(converter<std::string>::to(ctx, *r.payload))
                      : Py_NewRef(Py_None));
        return out.release();
    }
};
template <>
struct py_backend::converter<::pal::native_v1::persistence::archive_reference::Request> {
    using Value = ::pal::native_v1::persistence::archive_reference::Request;
    static optional<Value> from(context_t& ctx, PyObject* raw) {
        auto fields = table_py_detail::route_strings(ctx, raw);
        if (!fields || fields->size() != 5)
            return {};
        return Value{std::move((*fields)[0]), std::move((*fields)[1]), std::move((*fields)[2]),
                     std::move((*fields)[3]), std::move((*fields)[4])};
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::FrozenArchiveReference> {
    using Value = ::pal::native_v1::history::FrozenArchiveReference;
    static PyObject* to(context_t& ctx, Value value) {
        auto* batch =
            value.batch
                ? history_py_detail::checked(
                      converter<::pal::native_v1::persistence::archive_outbox::PreparedBatch>::to(
                          ctx, std::move(*value.batch)))
                : Py_NewRef(Py_None);
        return history_py_detail::checked(Py_BuildValue(
            "(iNNNN)", static_cast<int>(value.outcome.code),
            table_py_detail::diagnostic(ctx, value.outcome), PyBool_FromLong(value.legacy),
            converter<std::string>::to(ctx, std::move(value.header)), batch));
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::TableRead> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::history::TableRead const& r) {
        py_backend::object_ref out(history_py_detail::checked(PyTuple_New(3)),
                                   py_backend::ref_policy::owned);
        PyTuple_SET_ITEM(
            out.get(), 0,
            history_py_detail::checked(PyLong_FromLong(static_cast<int>(r.outcome.code))));
        PyTuple_SET_ITEM(out.get(), 1, table_py_detail::diagnostic(ctx, r.outcome));
        PyTuple_SET_ITEM(out.get(), 2, converter<std::string>::to(ctx, r.payload));
        return out.release();
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::TablePrepared> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::history::TablePrepared const& r) {
        py_backend::object_ref out(history_py_detail::checked(PyTuple_New(4)),
                                   py_backend::ref_policy::owned);
        PyTuple_SET_ITEM(
            out.get(), 0,
            history_py_detail::checked(PyLong_FromLong(static_cast<int>(r.outcome.code))));
        PyTuple_SET_ITEM(out.get(), 1, table_py_detail::diagnostic(ctx, r.outcome));
        PyTuple_SET_ITEM(out.get(), 2, table_py_detail::number(r.ticket.value));
        PyTuple_SET_ITEM(out.get(), 3, table_py_detail::tokens(r.tokens));
        return out.release();
    }
};
template <>
struct py_backend::converter<::pal::native_v1::history::cold_record::RecoveryReferences> {
    static PyObject* to(context_t& ctx,
                        ::pal::native_v1::history::cold_record::RecoveryReferences value) {
        using namespace table_py_detail;
        py_backend::object_ref rows(
            history_py_detail::checked(PyTuple_New(value.references.size())),
            py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < value.references.size(); ++i) {
            auto ref = std::move(value.references[i]);
            PyTuple_SET_ITEM(
                rows.get(), i,
                history_py_detail::checked(Py_BuildValue(
                    "(NNNKNN)", converter<std::string>::to(ctx, std::move(ref.snapshot_id)),
                    converter<std::string>::to(ctx, std::move(ref.path)),
                    converter<std::string>::to(ctx, std::move(ref.digest)),
                    static_cast<unsigned long long>(ref.size_bytes),
                    converter<std::string>::to(ctx, std::move(ref.origin_call_id)),
                    converter<std::string>::to(ctx, std::move(ref.coverage)))));
        }
        return history_py_detail::checked(Py_BuildValue(
            "(iNKNNN)", static_cast<int>(value.outcome.code), diagnostic(ctx, value.outcome),
            static_cast<unsigned long long>(value.count),
            catalog_py_detail::strings_to(ctx, value.replay_shapes), rows.release(),
            value.legacy ? converter<std::string>::to(ctx, std::move(*value.legacy))
                         : Py_NewRef(Py_None)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::TableSummaryIdentity> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::history::TableSummaryIdentity value) {
        return history_py_detail::checked(
            Py_BuildValue("(iNNNK)", static_cast<int>(value.outcome.code),
                          table_py_detail::diagnostic(ctx, value.outcome),
                          converter<std::string>::to(ctx, std::move(value.value.turn_id)),
                          converter<std::string>::to(ctx, std::move(value.value.source_id)),
                          static_cast<unsigned long long>(value.value.token)));
    }
};
template <> struct py_backend::converter<pal_live::HistorySelectionIdentity> {
    static PyObject* to(context_t& ctx, pal_live::HistorySelectionIdentity value) {
        using namespace ::pal::native_v1::history;
        py_backend::object_ref selection(converter<TableSelection>::to(ctx, value.selection),
                                         py_backend::ref_policy::owned);
        py_backend::object_ref identity(
            converter<TableSummaryIdentity>::to(ctx, std::move(value.identity)),
            py_backend::ref_policy::owned);
        py_backend::object_ref facts(
            value.seed_facts ? converter<SelectedSeedFacts>::to(ctx, std::move(*value.seed_facts))
                             : Py_NewRef(Py_None),
            py_backend::ref_policy::owned);
        if (!selection.get() || !identity.get() || !facts.get())
            return nullptr;
        return history_py_detail::checked(
            Py_BuildValue("(NNN)", selection.release(), identity.release(), facts.release()));
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::SummaryPresentation> {
    static PyObject* to(context_t& ctx,
                        ::pal::native_v1::history::SummaryPresentation const& value) {
        return history_py_detail::checked(
            Py_BuildValue("(iNNNNNNN)", static_cast<int>(value.outcome.code),
                          table_py_detail::diagnostic(ctx, value.outcome),
                          converter<std::string>::to(ctx, value.source_id),
                          converter<std::string>::to(ctx, value.rendered),
                          converter<std::string>::to(ctx, value.standalone),
                          converter<std::string>::to(ctx, value.metadata),
                          converter<std::string>::to(ctx, value.anchor),
                          converter<std::string>::to(ctx, value.replay)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::TableColdPrepared> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::history::TableColdPrepared const& r) {
        py_backend::object_ref out(history_py_detail::checked(PyTuple_New(7)),
                                   py_backend::ref_policy::owned);
        PyTuple_SET_ITEM(
            out.get(), 0,
            history_py_detail::checked(PyLong_FromLong(static_cast<int>(r.outcome.code))));
        PyTuple_SET_ITEM(out.get(), 1, table_py_detail::diagnostic(ctx, r.outcome));
        PyTuple_SET_ITEM(out.get(), 2, table_py_detail::number(r.ticket.value));
        PyTuple_SET_ITEM(out.get(), 3, table_py_detail::tokens(r.tokens));
        py_backend::object_ref ids(
            history_py_detail::checked(PyTuple_New(r.conversation_turns.size())),
            py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < r.conversation_turns.size(); ++i)
            PyTuple_SET_ITEM(ids.get(), i,
                             history_py_detail::checked(
                                 converter<std::string>::to(ctx, r.conversation_turns[i])));
        PyTuple_SET_ITEM(out.get(), 4, ids.release());
        PyTuple_SET_ITEM(
            out.get(), 5,
            history_py_detail::checked(converter<std::string>::to(ctx, r.summary_turn)));
        PyTuple_SET_ITEM(
            out.get(), 6,
            history_py_detail::checked(
                r.summary
                    ? converter<::pal::native_v1::history::SummaryPresentation>::to(ctx, *r.summary)
                    : Py_NewRef(Py_None)));
        return out.release();
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::TableColdSnapshotPrepared> {
    static PyObject* to(context_t& ctx,
                        ::pal::native_v1::history::TableColdSnapshotPrepared const& value) {
        using namespace ::pal::native_v1::history;
        auto* stamp =
            value.stamp ? converter<OwnerStamp>::to(ctx, *value.stamp) : Py_NewRef(Py_None);
        return history_py_detail::checked(
            Py_BuildValue("(NN)", converter<TableColdPrepared>::to(ctx, value.records), stamp));
    }
};
namespace table_py_detail {
inline PyObject* reference_row(py_backend::context_t& ctx, ToolReferencePin const& pin) {
    auto const& refs = pin.value;
    if (!refs) {
        PyErr_SetString(PyExc_RuntimeError, "history reference pin missing");
        return nullptr;
    }
    py_backend::object_ref row(history_py_detail::checked(PyTuple_New(4)),
                               py_backend::ref_policy::owned);
    PyTuple_SET_ITEM(
        row.get(), 0,
        history_py_detail::checked(py_backend::converter<std::string>::to(ctx, refs->turn_id)));
    PyTuple_SET_ITEM(
        row.get(), 1,
        history_py_detail::checked(py_backend::converter<ToolReferencePin>::to(ctx, pin)));
    PyTuple_SET_ITEM(row.get(), 2, Py_NewRef(refs->legacy ? Py_False : Py_True));
    PyTuple_SET_ITEM(row.get(), 3, number(refs->legacy ? refs->legacy->size() : refs->refs.size()));
    return row.release();
}
}
template <> struct py_backend::converter<::pal::native_v1::history::InitialSnapshotReferences> {
    static PyObject* to(context_t& ctx,
                        ::pal::native_v1::history::InitialSnapshotReferences const& r) {
        using namespace table_py_detail;
        py_backend::object_ref out(history_py_detail::checked(PyTuple_New(4)),
                                   py_backend::ref_policy::owned);
        PyTuple_SET_ITEM(out.get(), 0, number(static_cast<unsigned>(r.outcome.code)));
        PyTuple_SET_ITEM(out.get(), 1, diagnostic(ctx, r.outcome));
        PyTuple_SET_ITEM(out.get(), 2, number(r.epoch.value));
        py_backend::object_ref rows(history_py_detail::checked(PyTuple_New(r.rows.size())),
                                    py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < r.rows.size(); ++i) {
            auto const& row = r.rows[i];
            auto* legacy = std::get_if<std::string>(&row);
            PyTuple_SET_ITEM(rows.get(), i,
                             history_py_detail::checked(
                                 legacy ? converter<std::string>::to(ctx, *legacy)
                                        : reference_row(ctx, std::get<ToolReferencePin>(row))));
        }
        PyTuple_SET_ITEM(out.get(), 3, rows.release());
        return out.release();
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::TableCompactPrepared> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::history::TableCompactPrepared const& r) {
        using namespace table_py_detail;
        py_backend::object_ref out(history_py_detail::checked(PyTuple_New(6)),
                                   py_backend::ref_policy::owned);
        PyTuple_SET_ITEM(
            out.get(), 0,
            history_py_detail::checked(PyLong_FromLong(static_cast<int>(r.outcome.code))));
        PyTuple_SET_ITEM(out.get(), 1, diagnostic(ctx, r.outcome));
        PyTuple_SET_ITEM(out.get(), 2, number(r.ticket.value));
        PyTuple_SET_ITEM(out.get(), 3, number(r.seed_token.value));
        py_backend::object_ref rows(history_py_detail::checked(PyTuple_New(r.successors.size())),
                                    py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < r.successors.size(); ++i)
            PyTuple_SET_ITEM(rows.get(), i,
                             history_py_detail::checked(reference_row(ctx, r.successors[i])));
        PyTuple_SET_ITEM(out.get(), 4, rows.release());
        PyTuple_SET_ITEM(out.get(), 5,
                         history_py_detail::checked(catalog_py_detail::strings_to(ctx, r.retired)));
        return out.release();
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::ContinuityAnchorRequest> {
    using Input = ::pal::native_v1::history::ContinuityAnchorRequest;
    static optional<Input> from(context_t& ctx, PyObject* value) {
        auto invalid = [] {
            Input result;
            result.valid = false;
            return result;
        };
        if (!PyTuple_CheckExact(value) || PyTuple_GET_SIZE(value) != 5)
            return invalid();
        auto turn = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 0));
        auto source = converter<std::string>::from(ctx, PyTuple_GET_ITEM(value, 1));
        auto expected = history_py_detail::integer(PyTuple_GET_ITEM(value, 2));
        auto visible = table_py_detail::route_strings(ctx, PyTuple_GET_ITEM(value, 3));
        auto* references = PyTuple_GET_ITEM(value, 4);
        if (!turn || !source || !expected || !visible || !PyBool_Check(references))
            return invalid();
        return Input{true,        std::move(*turn),    std::move(*source),
                     {*expected}, std::move(*visible), references == Py_True};
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::TableToolPrepared> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::history::TableToolPrepared const& r) {
        using namespace table_py_detail;
        py_backend::object_ref out(history_py_detail::checked(PyTuple_New(8)),
                                   py_backend::ref_policy::owned);
        PyTuple_SET_ITEM(
            out.get(), 0,
            history_py_detail::checked(PyLong_FromLong(static_cast<int>(r.outcome.code))));
        PyTuple_SET_ITEM(out.get(), 1, diagnostic(ctx, r.outcome));
        PyTuple_SET_ITEM(out.get(), 2, number(r.ticket.value));
        PyTuple_SET_ITEM(out.get(), 3, number(r.token.value));
        PyTuple_SET_ITEM(
            out.get(), 4,
            history_py_detail::checked(
                converter<::pal::native_v1::history::ToolRollbackPin>::to(ctx, r.rollback)));
        auto const& refs = r.references.value;
        PyTuple_SET_ITEM(
            out.get(), 5,
            history_py_detail::checked(converter<ToolReferencePin>::to(ctx, r.references)));
        PyTuple_SET_ITEM(out.get(), 6, Py_NewRef(refs && !refs->legacy ? Py_True : Py_False));
        PyTuple_SET_ITEM(
            out.get(), 7,
            number(refs ? (refs->legacy ? refs->legacy->size() : refs->refs.size()) : 0));
        return out.release();
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::TableContinuityAnchor> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::history::TableContinuityAnchor value) {
        using namespace ::pal::native_v1::history;
        py_backend::object_ref mutation(converter<TableToolPrepared>::to(ctx, value.mutation),
                                        py_backend::ref_policy::owned);
        py_backend::object_ref anchor(converter<std::string>::to(ctx, std::move(value.anchor)),
                                      py_backend::ref_policy::owned);
        if (!mutation.get() || !anchor.get())
            return nullptr;
        return history_py_detail::checked(
            Py_BuildValue("(NN)", mutation.release(), anchor.release()));
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::TableRecordPrepared> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::history::TableRecordPrepared const& r) {
        using namespace table_py_detail;
        py_backend::object_ref out(history_py_detail::checked(PyTuple_New(9)),
                                   py_backend::ref_policy::owned);
        PyTuple_SET_ITEM(
            out.get(), 0,
            history_py_detail::checked(PyLong_FromLong(static_cast<int>(r.outcome.code))));
        PyTuple_SET_ITEM(out.get(), 1, diagnostic(ctx, r.outcome));
        PyTuple_SET_ITEM(out.get(), 2, number(r.ticket.value));
        PyTuple_SET_ITEM(out.get(), 3, number(r.token.value));
        PyTuple_SET_ITEM(out.get(), 4, Py_NewRef(r.changed ? Py_True : Py_False));
        PyTuple_SET_ITEM(
            out.get(), 5,
            history_py_detail::checked(converter<RecordRollbackPin>::to(ctx, r.rollback)));
        auto const& refs = r.references.value;
        PyTuple_SET_ITEM(
            out.get(), 6,
            history_py_detail::checked(converter<ToolReferencePin>::to(ctx, r.references)));
        PyTuple_SET_ITEM(out.get(), 7, Py_NewRef(refs && !refs->legacy ? Py_True : Py_False));
        PyTuple_SET_ITEM(
            out.get(), 8,
            number(refs ? (refs->legacy ? refs->legacy->size() : refs->refs.size()) : 0));
        return out.release();
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::TableContextPrepared> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::history::TableContextPrepared const& r) {
        using namespace table_py_detail;
        py_backend::object_ref out(history_py_detail::checked(PyTuple_New(8)),
                                   py_backend::ref_policy::owned);
        PyTuple_SET_ITEM(
            out.get(), 0,
            history_py_detail::checked(PyLong_FromLong(static_cast<int>(r.outcome.code))));
        PyTuple_SET_ITEM(out.get(), 1, diagnostic(ctx, r.outcome));
        PyTuple_SET_ITEM(out.get(), 2, number(r.ticket.value));
        PyTuple_SET_ITEM(out.get(), 3, number(r.token.value));
        PyTuple_SET_ITEM(out.get(), 4, Py_NewRef(r.changed ? Py_True : Py_False));
        auto const& refs = r.references.value;
        PyTuple_SET_ITEM(
            out.get(), 5,
            history_py_detail::checked(converter<ToolReferencePin>::to(ctx, r.references)));
        PyTuple_SET_ITEM(out.get(), 6, Py_NewRef(refs && !refs->legacy ? Py_True : Py_False));
        PyTuple_SET_ITEM(
            out.get(), 7,
            number(refs ? (refs->legacy ? refs->legacy->size() : refs->refs.size()) : 0));
        return out.release();
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::TablePromptPlanPrepared> {
    static PyObject* to(context_t& ctx,
                        ::pal::native_v1::history::TablePromptPlanPrepared const& r) {
        using namespace table_py_detail;
        return history_py_detail::checked(
            Py_BuildValue("(iNNN)", static_cast<int>(r.outcome.code), diagnostic(ctx, r.outcome),
                          converter<TableContextPrepared>::to(ctx, r.mutation),
                          converter<std::string>::to(ctx, r.frozen)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::TableIndex> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::history::TableIndex const& r) {
        py_backend::object_ref out(history_py_detail::checked(PyTuple_New(3)),
                                   py_backend::ref_policy::owned);
        PyTuple_SET_ITEM(
            out.get(), 0,
            history_py_detail::checked(PyLong_FromLong(static_cast<int>(r.outcome.code))));
        PyTuple_SET_ITEM(out.get(), 1, table_py_detail::diagnostic(ctx, r.outcome));
        py_backend::object_ref keys(history_py_detail::checked(PyTuple_New(r.keys.size())),
                                    py_backend::ref_policy::owned);
        for (std::size_t i = 0; i < r.keys.size(); ++i) {
            py_backend::object_ref key(history_py_detail::checked(PyTuple_New(2)),
                                       py_backend::ref_policy::owned);
            PyTuple_SET_ITEM(key.get(), 0, converter<std::string>::to(ctx, r.keys[i].id));
            PyTuple_SET_ITEM(key.get(), 1, table_py_detail::number(r.keys[i].token));
            PyTuple_SET_ITEM(keys.get(), i, key.release());
        }
        PyTuple_SET_ITEM(out.get(), 2, keys.release());
        return out.release();
    }
};
template <> struct py_backend::converter<::pal::native_v1::history::TableRoundRead> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::history::TableRoundRead const& r) {
        py_backend::object_ref value(Py_NewRef(Py_None), py_backend::ref_policy::owned);
        if (r.round) {
            auto const& draft = *r.round;
            py_backend::object_ref tuple(history_py_detail::checked(PyTuple_New(5)),
                                         py_backend::ref_policy::owned);
            PyTuple_SET_ITEM(tuple.get(), 0, table_py_detail::number(draft.base_token));
            PyTuple_SET_ITEM(tuple.get(), 1, table_py_detail::number(draft.revision));
            PyTuple_SET_ITEM(tuple.get(), 2, table_py_detail::number(draft.prefix_count));
            PyTuple_SET_ITEM(tuple.get(), 3, converter<std::string>::to(ctx, draft.message_id));
            PyTuple_SET_ITEM(tuple.get(), 4, converter<std::string>::to(ctx, draft.payload));
            value = std::move(tuple);
        }
        py_backend::object_ref diagnosis(table_py_detail::diagnostic(ctx, r.outcome),
                                         py_backend::ref_policy::owned);
        return history_py_detail::checked(Py_BuildValue("(iNN)", static_cast<int>(r.outcome.code),
                                                        diagnosis.release(), value.release()));
    }
};
}
