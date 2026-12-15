#pragma once
namespace portal {
namespace logical_py_detail {
namespace snap = ::pal::native_v1::execution::snapshots;
template <> struct Reader<snap::OwnerKind> {
    static std::optional<snap::OwnerKind> from(ContextT& c, PyObject* v) {
        auto n = read<std::uint64_t>(c, v);
        if (!n || *n < 1 || *n > 5)
            return {};
        return static_cast<snap::OwnerKind>(*n);
    }
};
template <> struct Reader<snap::LedgerNumber> {
    static std::optional<snap::LedgerNumber> from(ContextT& c, PyObject* v) {
        auto n = read<std::uint64_t>(c, v);
        if (!n)
            return {};
        return snap::LedgerNumber{*n};
    }
};
template <> struct Reader<snap::ClaimNumber> {
    static std::optional<snap::ClaimNumber> from(ContextT& c, PyObject* v) {
        auto n = read<std::uint64_t>(c, v);
        if (!n)
            return {};
        return snap::ClaimNumber{*n};
    }
};
template <> struct Reader<snap::Ref> {
    static std::optional<snap::Ref> from(ContextT& c, PyObject* v) {
        return aggregate<snap::Ref, std::string, std::string, std::string, std::uint64_t,
                         std::string, std::string>(c, v);
    }
};
template <> struct Reader<snap::OwnerKey> {
    static std::optional<snap::OwnerKey> from(ContextT& c, PyObject* v) {
        return aggregate<snap::OwnerKey, snap::OwnerKind, std::string, std::string>(c, v);
    }
};
template <> struct Reader<snap::PendingKey> {
    static std::optional<snap::PendingKey> from(ContextT& c, PyObject* v) {
        return aggregate<snap::PendingKey, std::string, std::string>(c, v);
    }
};
template <> struct Reader<snap::OwnerUpdate> {
    static std::optional<snap::OwnerUpdate> from(ContextT& c, PyObject* v) {
        return aggregate<snap::OwnerUpdate, snap::OwnerKey, std::vector<snap::Ref>>(c, v);
    }
};
template <> struct Reader<snap::Transfer> {
    static std::optional<snap::Transfer> from(ContextT& c, PyObject* v) {
        return aggregate<snap::Transfer, std::vector<snap::OwnerUpdate>,
                         std::vector<snap::OwnerKey>>(c, v);
    }
};
template <> struct Reader<snap::PendingUpdate> {
    static std::optional<snap::PendingUpdate> from(ContextT& c, PyObject* v) {
        return aggregate<snap::PendingUpdate, snap::PendingKey, std::vector<snap::Ref>>(c, v);
    }
};
template <> struct Reader<snap::PinRequest> {
    static std::optional<snap::PinRequest> from(ContextT& c, PyObject* v) {
        return aggregate<snap::PinRequest, std::string, std::string>(c, v);
    }
};
template <> struct Reader<snap::files::StreamRange> {
    static std::optional<snap::files::StreamRange> from(ContextT& c, PyObject* value) {
        return aggregate<snap::files::StreamRange, std::string, std::string, std::uint64_t,
                         std::uint64_t>(c, value);
    }
};
template <> struct Reader<snap::Settlement> {
    static std::optional<snap::Settlement> from(ContextT& c, PyObject* v) {
        return aggregate<snap::Settlement, snap::ClaimNumber, std::string, bool>(c, v);
    }
};
template <> struct Writer<snap::LedgerNumber> {
    static PyObject* to(ContextT& c, snap::LedgerNumber v) {
        return write(c, v.value);
    }
};
template <> struct Writer<snap::ClaimNumber> {
    static PyObject* to(ContextT& c, snap::ClaimNumber v) {
        return write(c, v.value);
    }
};
template <> struct Writer<snap::OwnerKind> {
    static PyObject* to(ContextT&, snap::OwnerKind v) {
        return PyLong_FromLong(static_cast<int>(v));
    }
};
template <> struct Writer<snap::OwnerKey> {
    static PyObject* to(ContextT& c, snap::OwnerKey const& v) {
        return pack(c, v.kind, v.scope, v.turn);
    }
};
template <> struct Writer<snap::Ref> {
    static PyObject* to(ContextT& c, snap::Ref const& v) {
        return pack(c, v.id, v.path, v.digest, v.size, v.origin, v.coverage);
    }
};
template <> struct Writer<snap::Claim> {
    static PyObject* to(ContextT& c, snap::Claim const& v) {
        return pack(c, v.ticket, v.ref);
    }
};
}
namespace snapshot_py_detail {
using namespace ::pal::native_v1::execution::snapshots;
template <class C, class T> optional<Command> command(py_backend::context_t& c, PyObject* v) {
    auto value = logical_py_detail::read<T>(c, v);
    if (!value)
        return {};
    return optional<Command>(Command{C{std::move(*value)}});
}
#ifdef PAL_NATIVE_HISTORY_PAYLOAD
struct HistoryRefs {
    std::string turn;
    std::vector<Ref> refs;
};
inline std::optional<HistoryRefs> history_refs(py_backend::context_t& c, PyObject* value) {
    auto pin = py_backend::converter<::pal::native_v1::history::ToolReferencePin>::from(c, value);
    if (!pin || pin->value->legacy)
        return {};
    std::vector<Ref> refs;
    refs.reserve(pin->value->refs.size());
    for (auto const& ref : pin->value->refs)
        refs.push_back({ref.snapshot_id, ref.path, ref.digest, ref.size_bytes, ref.origin_call_id,
                        ref.coverage});
    return HistoryRefs{pin->value->turn_id, std::move(refs)};
}
#endif
template <class C> optional<Command> empty_command(PyObject* v) {
    if (v != Py_None)
        return {};
    return optional<Command>(Command{C{}});
}
}
template <> struct py_backend::converter<::pal::native_v1::execution::snapshots::LedgerNumber> {
    static optional<::pal::native_v1::execution::snapshots::LedgerNumber> from(context_t& c,
                                                                               PyObject* v) {
        auto value =
            logical_py_detail::read<::pal::native_v1::execution::snapshots::LedgerNumber>(c, v);
        if (!value)
            return {};
        return *value;
    }
};
template <> struct py_backend::converter<::pal::native_v1::execution::snapshots::Command> {
    static optional<::pal::native_v1::execution::snapshots::Command> from(context_t& c,
                                                                          PyObject* value) {
        using namespace snapshot_py_detail;
        if (!catalog_py_detail::tuple(value, 2))
            return {};
        auto op = history_py_detail::integer(PyTuple_GET_ITEM(value, 0));
        if (!op)
            return {};
        auto* v = PyTuple_GET_ITEM(value, 1);
        switch (*op) {
        case 1:
            return command<Own, OwnerUpdate>(c, v);
        case 2:
            return command<TransferOwners, Transfer>(c, v);
        case 3:
            return command<Retain, PendingUpdate>(c, v);
        case 4:
            return command<Release, OwnerKey>(c, v);
        case 5:
            return command<FinishDelivery, PendingKey>(c, v);
        case 6:
            return command<FinishRefs, std::vector<std::string>>(c, v);
        case 7:
            return command<PinHistory, PinRequest>(c, v);
        case 8:
            return command<LoanRequest, std::string>(c, v);
        case 9:
            return command<FinishTurn, std::string>(c, v);
        case 10:
            return command<DropHistory, std::string>(c, v);
        case 11:
            return empty_command<DetachHistories>(v);
        case 12:
            return empty_command<ResetTransient>(v);
        case 13:
            return empty_command<DiscardPending>(v);
        case 14:
            return command<Restore, std::vector<Ref>>(c, v);
        case 15:
            return empty_command<FinishRestore>(v);
        case 16:
            return empty_command<Disable>(v);
        case 17:
            return command<Lookup, std::string>(c, v);
        case 18:
            return empty_command<References>(v);
        case 21:
            return empty_command<IsConservative>(v);
        case 23:
            return command<RecoverOwner, OwnerUpdate>(c, v);
        case 24:
            return command<ExtendOwner, OwnerUpdate>(c, v);
#ifdef PAL_NATIVE_HISTORY_PAYLOAD
        case 25: {
            auto refs = history_refs(c, v);
            if (!refs)
                return {};
            return Command{ValidateHistoryReferences{std::move(refs->refs)}};
        }
        case 26: {
            if (!catalog_py_detail::tuple(v, 2))
                return {};
            auto scope = converter<std::string>::from(c, PyTuple_GET_ITEM(v, 0));
            auto refs = history_refs(c, PyTuple_GET_ITEM(v, 1));
            if (!scope || !refs || refs->turn.empty())
                return {};
            Transfer transfer;
            transfer.successors.push_back(
                {{OwnerKind::history, std::move(*scope), std::move(refs->turn)},
                 std::move(refs->refs)});
            return Command{TransferOwners{std::move(transfer)}};
        }
        case 27: {
            if (!catalog_py_detail::tuple(v, 3))
                return {};
            auto scope = converter<std::string>::from(c, PyTuple_GET_ITEM(v, 0));
            auto* pins = PyTuple_GET_ITEM(v, 1);
            auto retired = catalog_py_detail::strings(c, PyTuple_GET_ITEM(v, 2));
            if (!scope || scope->empty() || !PyTuple_CheckExact(pins) || !retired)
                return {};
            Transfer transfer;
            std::set<std::string, std::less<>> ids;
            transfer.successors.reserve(PyTuple_GET_SIZE(pins));
            transfer.retire.reserve(retired->size());
            for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(pins); ++i) {
                auto refs = history_refs(c, PyTuple_GET_ITEM(pins, i));
                if (!refs || refs->turn.empty() || !ids.insert(refs->turn).second)
                    return {};
                transfer.successors.push_back(
                    {{OwnerKind::history, *scope, std::move(refs->turn)}, std::move(refs->refs)});
            }
            for (auto& id : *retired) {
                if (id.empty() || !ids.insert(id).second)
                    return {};
                transfer.retire.push_back({OwnerKind::history, *scope, std::move(id)});
            }
            return Command{TransferOwners{std::move(transfer)}};
        }
        case 28: {
            if (!PyTuple_CheckExact(v))
                return {};
            ValidateHistoryReferences batch;
            std::set<std::string, std::less<>> ids;
            for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(v); ++i) {
                auto refs = history_refs(c, PyTuple_GET_ITEM(v, i));
                if (!refs || refs->turn.empty() || !ids.insert(refs->turn).second)
                    return {};
                batch.refs.insert(batch.refs.end(), std::make_move_iterator(refs->refs.begin()),
                                  std::make_move_iterator(refs->refs.end()));
            }
            return Command{std::move(batch)};
        }
#endif
        case 29:
            return command<ValidateRestoreReferences, std::vector<Ref>>(c, v);
        default:
            return {};
        }
    }
};
namespace snapshot_file_py_detail {
using namespace ::pal::native_v1::execution::snapshots;
using namespace ::pal::native_v1::execution::snapshots::files;
}
template <>
struct py_backend::converter<::pal::native_v1::execution::snapshots::files::CaptureNumber> {
    static optional<::pal::native_v1::execution::snapshots::files::CaptureNumber>
    from(context_t& c, PyObject* value) {
        auto number = logical_py_detail::read<std::uint64_t>(c, value);
        if (!number || !*number)
            return {};
        return ::pal::native_v1::execution::snapshots::files::CaptureNumber{*number};
    }
};
template <>
struct py_backend::converter<::pal::native_v1::execution::snapshots::files::CaptureRequest> {
    static optional<::pal::native_v1::execution::snapshots::files::CaptureRequest>
    from(context_t& c, PyObject* value) {
        using namespace snapshot_file_py_detail;
        auto parsed =
            logical_py_detail::aggregate<CaptureRequest, PendingKey, std::string>(c, value);
        if (!parsed)
            return {};
        return std::move(*parsed);
    }
};
template <>
struct py_backend::converter<::pal::native_v1::execution::snapshots::files::PreviewRequest> {
    static optional<::pal::native_v1::execution::snapshots::files::PreviewRequest>
    from(context_t& c, PyObject* value) {
        using namespace snapshot_file_py_detail;
        auto parsed = logical_py_detail::aggregate<PreviewRequest, Ref, std::uint64_t>(c, value);
        if (!parsed)
            return {};
        return std::move(*parsed);
    }
};
template <>
struct py_backend::converter<::pal::native_v1::execution::snapshots::files::CaptureCommand> {
    static optional<::pal::native_v1::execution::snapshots::files::CaptureCommand>
    from(context_t& c, PyObject* command) {
        using namespace snapshot_file_py_detail;
        if (!catalog_py_detail::tuple(command, 2))
            return {};
        auto op = history_py_detail::integer(PyTuple_GET_ITEM(command, 0));
        if (!op)
            return {};
        auto* value = PyTuple_GET_ITEM(command, 1);
        if (*op == 1 && PyBytes_CheckExact(value))
            return CaptureCommand{AppendBytes{std::string(
                PyBytes_AS_STRING(value), static_cast<std::size_t>(PyBytes_GET_SIZE(value)))}};
        if (*op == 2 && value == Py_None)
            return CaptureCommand{Finalize{}};
        if (*op == 3 && value == Py_None)
            return CaptureCommand{Abandon{}};
        if (*op == 4) {
            auto streams = logical_py_detail::read<std::vector<StreamRange>>(c, value);
            if (streams)
                return CaptureCommand{AppendStreams{std::move(*streams)}};
        }
        return {};
    }
};
template <>
struct py_backend::converter<::pal::native_v1::execution::snapshots::files::CaptureReply> {
    static PyObject* to(context_t& c,
                        ::pal::native_v1::execution::snapshots::files::CaptureReply const& reply) {
        std::optional<std::uint64_t> flow;
        if (reply.flow_failure)
            flow = static_cast<std::uint64_t>(*reply.flow_failure);
        auto failure = std::tuple{static_cast<std::uint64_t>(reply.failure.code),
                                  static_cast<std::uint64_t>(reply.failure.stage),
                                  static_cast<std::int64_t>(reply.failure.system_error),
                                  static_cast<std::int64_t>(reply.failure.cleanup_error)};
        return logical_py_detail::pack(
            c, static_cast<std::uint64_t>(reply.code), reply.number.value, reply.active,
            reply.physical_published, static_cast<std::uint64_t>(reply.extent), failure,
            static_cast<std::int64_t>(reply.backend_status),
            static_cast<std::uint64_t>(reply.publication), flow, reply.reference);
    }
};
namespace logical_py_detail {
template <> struct Writer<snap::files::Failure> {
    static PyObject* to(ContextT& c, snap::files::Failure const& failure) {
        return pack(c, static_cast<std::uint64_t>(failure.code),
                    static_cast<std::uint64_t>(failure.stage),
                    static_cast<std::int64_t>(failure.system_error),
                    static_cast<std::int64_t>(failure.cleanup_error));
    }
};
template <> struct Writer<snap::files::PreviewChunks> {
    static PyObject* to(ContextT& c, snap::files::PreviewChunks const& value) {
        return pack(c, value.head, value.tail, value.omitted);
    }
};
template <> struct Writer<snap::files::OrphanFailure> {
    static PyObject* to(ContextT& c, snap::files::OrphanFailure const& value) {
        return pack(c, value.name, value.failure);
    }
};
template <> struct Writer<snap::files::RemovalResult> {
    static PyObject* to(ContextT& c, snap::files::RemovalResult const& value) {
        return pack(c, value.ticket.ticket, value.ticket.id, value.attempted, value.failure);
    }
};
}
template <> struct py_backend::converter<::pal::native_v1::execution::snapshots::files::ReapReply> {
    static PyObject* to(context_t& c,
                        ::pal::native_v1::execution::snapshots::files::ReapReply const& reply) {
        std::optional<std::uint64_t> flow;
        if (reply.flow_failure)
            flow = static_cast<std::uint64_t>(*reply.flow_failure);
        return logical_py_detail::pack(
            c, static_cast<std::uint64_t>(reply.code), static_cast<std::uint64_t>(reply.authority),
            static_cast<std::uint64_t>(reply.extent),
            static_cast<std::int64_t>(reply.backend_status), flow, reply.removals);
    }
};
template <>
struct py_backend::converter<::pal::native_v1::execution::snapshots::files::SweepReply> {
    static PyObject* to(context_t& c,
                        ::pal::native_v1::execution::snapshots::files::SweepReply const& reply) {
        std::optional<std::uint64_t> flow;
        if (reply.flow_failure)
            flow = static_cast<std::uint64_t>(*reply.flow_failure);
        return logical_py_detail::pack(
            c, static_cast<std::uint64_t>(reply.code), static_cast<std::uint64_t>(reply.authority),
            static_cast<std::uint64_t>(reply.extent),
            static_cast<std::int64_t>(reply.backend_status), flow, reply.evidence.failure,
            reply.evidence.removed, reply.evidence.failures);
    }
};
template <>
struct py_backend::converter<::pal::native_v1::execution::snapshots::files::PreviewReply> {
    static PyObject* to(context_t& c,
                        ::pal::native_v1::execution::snapshots::files::PreviewReply const& reply) {
        std::optional<std::uint64_t> flow;
        if (reply.flow_failure)
            flow = static_cast<std::uint64_t>(*reply.flow_failure);
        return logical_py_detail::pack(c, static_cast<std::uint64_t>(reply.code),
                                       static_cast<std::uint64_t>(reply.authority),
                                       static_cast<std::uint64_t>(reply.extent),
                                       static_cast<std::int64_t>(reply.backend_status), flow,
                                       reply.failure, reply.value, reply.needs_reap);
    }
};
template <class T>
struct py_backend::converter<::pal::native_v1::execution::snapshots::Receipt<T>> {
    static PyObject* to(context_t& c, ::pal::native_v1::execution::snapshots::Receipt<T> const& v) {
        using namespace ::pal::native_v1::execution::snapshots;
        if (v.code != Code::ok)
            return history_py_detail::checked(
                Py_BuildValue("(iO)", static_cast<int>(v.code), Py_None));
        return history_py_detail::checked(
            Py_BuildValue("(iN)", static_cast<int>(v.code),
                          history_py_detail::checked(logical_py_detail::write(c, v.value))));
    }
};
template <> struct py_backend::converter<::pal::native_v1::execution::snapshots::Response> {
    static PyObject* to(context_t& c, ::pal::native_v1::execution::snapshots::Response const& v) {
        return std::visit(
            [&](auto const& item) -> PyObject* {
                using T = std::remove_cvref_t<decltype(item)>;
                if constexpr (std::is_same_v<T, std::monostate>)
                    return history_py_detail::checked(
                        Py_BuildValue("(iiO)", static_cast<int>(v.code), 0, Py_None));
                else
                    return history_py_detail::checked(Py_BuildValue(
                        "(iiN)", static_cast<int>(v.code), static_cast<int>(v.value.index()),
                        history_py_detail::checked(logical_py_detail::write(c, item))));
            },
            v.value);
    }
};
}
