#pragma once
namespace portal {
namespace notice_py_detail {
using namespace ::pal::native_v1;
using namespace ::pal::native_v1::live;
using Ref = py_backend::object_ref;
inline Ref owned(PyObject* value) {
    return Ref(history_py_detail::checked(value), py_backend::ref_policy::owned);
}
inline PyObject* text(std::string_view value) {
    return history_py_detail::checked(
        PyUnicode_FromStringAndSize(value.data(), static_cast<Py_ssize_t>(value.size())));
}
inline PyObject* number(std::uint64_t value) {
    return history_py_detail::checked(PyLong_FromUnsignedLongLong(value));
}
inline PyObject* identity(std::uint64_t value) {
    return text(std::to_string(value));
}
struct Dict {
    Ref value = owned(PyDict_New());
    void put(char const* key, PyObject* item) {
        auto v = owned(item);
        if (PyDict_SetItemString(value.get(), key, v.get()) != 0)
            throw py_backend::python_error("native notice field conversion failed");
    }
    void str(char const* key, std::string_view v) {
        put(key, text(v));
    }
    PyObject* release() {
        return value.release();
    }
};
struct List {
    Ref value = owned(PyList_New(0));
    void push(PyObject* item) {
        auto v = owned(item);
        if (PyList_Append(value.get(), v.get()) != 0)
            throw py_backend::python_error("native notice list conversion failed");
    }
    PyObject* release() {
        return value.release();
    }
};
template <class E, std::size_t N>
std::string_view enum_name(E value, std::string_view const (&names)[N]) {
    auto i = static_cast<std::size_t>(value);
    if (i >= N)
        throw py_backend::python_error("invalid native notice enum");
    return names[i];
}
inline auto name(TurnKind v) {
    constexpr std::string_view n[] = {"chat", "background"};
    return enum_name(v, n);
}
inline auto name(Admission v) {
    constexpr std::string_view n[] = {"eligible",   "barrier",  "running",
                                      "finalizing", "draining", "user_priority"};
    return enum_name(v, n);
}
inline auto name(BackgroundUnavailable v) {
    constexpr std::string_view n[] = {"closing", "generation_exhausted", "transition_rejected"};
    return enum_name(v, n);
}
inline auto name(TimerDisposition v) {
    constexpr std::string_view n[] = {"due", "cancelled", "shutdown", "unavailable"};
    return enum_name(v, n);
}
inline auto name(ExitKind v) {
    constexpr std::string_view n[] = {"completed", "interrupted", "aborted"};
    return enum_name(v, n);
}
inline auto name(FaultKind v) {
    constexpr std::string_view n[] = {"schema",          "stale",     "unavailable",
                                      "revoked",         "cancelled", "outbox_rejected",
                                      "closure_pending", "transport", "unsupported"};
    return enum_name(v, n);
}
inline auto name(MemoryStatus v) {
    constexpr std::string_view n[] = {"closed", "pending", "unconfirmed"};
    return enum_name(v, n);
}
inline auto name(ClosePoint v) {
    constexpr std::string_view n[] = {"not_attempted", "saved", "degraded", "unconfirmed"};
    return enum_name(v, n);
}
inline auto name(OwnerEventKind v) {
    constexpr std::string_view n[] = {"user", "control", "ordinary"};
    return enum_name(v, n);
}
inline auto name(ControlWorkKind v) {
    constexpr std::string_view n[] = {"idle_operation", "context_change", "memory_maintenance",
                                      "reset", "temporary_turn"};
    return enum_name(v, n);
}
inline auto name(ControlUnavailable v) {
    constexpr std::string_view n[] = {"closing",         "cancelled",   "stale",
                                      "barrier",         "active_turn", "pending_users",
                                      "pending_sources", "owner_busy",  "unresolved_close"};
    return enum_name(v, n);
}
inline auto name(ControlReleaseDisposition v) {
    constexpr std::string_view n[] = {"released", "stale"};
    return enum_name(v, n);
}
inline PyObject* owner(Lease const& v) {
    Dict d;
    d.str("turn", v.turn_id);
    d.str("kind", name(v.kind));
    d.put("generation", identity(v.generation));
    return d.release();
}
inline PyObject* owner(ControlLease const& v) {
    Dict d;
    d.put("reference", identity(v.reference));
    d.str("kind", name(v.kind));
    return d.release();
}
inline PyObject* close(CloseCode const& v) {
    Dict d;
    d.str("memory", name(v.memory));
    d.str("checkpoint", name(v.checkpoint));
    d.put("diagnostic", v.diagnostic ? text(name(*v.diagnostic)) : Py_NewRef(Py_None));
    return d.release();
}
inline PyObject* user_text(UserInput const& v) {
    return v.text ? text(*v.text) : Py_NewRef(Py_None);
}
inline PyObject* input(UserInput const& v) {
    Dict d;
    d.str("message_id", v.message_id);
    d.put("text", user_text(v));
    d.str("binding", v.binding);
    return d.release();
}
inline void append_presentation(py_backend::context_t& ctx, List& args,
                                AcceptedText const& source) {
#if defined(PAL_NATIVE_HISTORY_PAYLOAD) || defined(PAL_NATIVE_MODEL_SERVICE)
    if (source.response) {
        auto pin = owned(py_backend::converter<ir::ResponseRef>::to(ctx, source.response));
        auto size = owned(number(source.bytes));
        args.push(Py_BuildValue("(NN)", pin.release(), size.release()));
    }
#endif
}
// The Python effect owner can return a slice of this immutable native snapshot
// after checking the route bindings. The snapshot may outlive the resident.
struct RegisteredPrefix {
    std::string turn;
    std::vector<history::RegisteredBody> members;
};
inline constexpr char prefix_name[] = "pal.native.registered_interjection.v1";
inline void destroy_prefix(PyObject* capsule) noexcept {
    delete static_cast<RegisteredPrefix*>(PyCapsule_GetPointer(capsule, prefix_name));
}
inline void append_prefix(List& args, Interject const& request, std::string const& turn) {
    if (!std::any_of(request.prefix.begin(), request.prefix.end(),
                     [](auto const& input) { return bool(input.body); })) {
        List prefix;
        for (auto const& item : request.prefix)
            prefix.push(input(item));
        args.push(prefix.release());
        return;
    }
    auto snapshot = std::make_unique<RegisteredPrefix>();
    snapshot->turn = turn;
    snapshot->members.reserve(request.prefix.size());
    auto routes = owned(PyTuple_New(static_cast<Py_ssize_t>(request.prefix.size())));
    for (std::size_t i = 0; i < request.prefix.size(); ++i) {
        auto const& item = request.prefix[i];
        snapshot->members.push_back(item.body);
        auto row = owned(PyTuple_New(3));
        PyTuple_SET_ITEM(row.get(), 0, text(item.message_id));
        PyTuple_SET_ITEM(row.get(), 1, text(item.binding));
        PyTuple_SET_ITEM(row.get(), 2, PyBool_FromLong(bool(item.body)));
        PyTuple_SET_ITEM(routes.get(), static_cast<Py_ssize_t>(i), row.release());
    }
    auto capsule = owned(PyCapsule_New(snapshot.get(), prefix_name, destroy_prefix));
    (void)snapshot.release();
    args.push(routes.release());
    args.push(capsule.release());
}
inline void effect(py_backend::context_t& ctx, Dict& d, EffectNoticeValue const& value) {
    d.str("type", "effect");
    d.put("attempt", identity(value.attempt));
    d.put("owner", owner(value.ticket.owner));
    List args;
    args.push(text(value.ticket.owner.turn_id));
    args.push(number(value.ticket.owner.generation));
    args.push(number(value.ticket.sequence));
    std::visit(
        [&]<class Op>(Op const& op) {
            if constexpr (std::is_same_v<Op, Open>) {
                d.str("operation", "open");
                args.push(text(op.opening.message_id));
                args.push(user_text(op.opening));
                args.push(text(op.opening.binding));
            } else if constexpr (std::is_same_v<Op, OpenBackground>) {
                d.str("operation", "open_background");
                args.push(number(op.opening.reference));
            } else if constexpr (std::is_same_v<Op, Preflight>) {
                d.str("operation", "preflight");
                args.push(number(value.round));
                args.push(PyBool_FromLong(op.mode == RoundMode::finalization));
            } else if constexpr (std::is_same_v<Op, Interject>) {
                d.str("operation", "interject");
                append_prefix(args, op, value.ticket.owner.turn_id);
            } else if constexpr (std::is_same_v<Op, Generate>) {
                d.str("operation", "generate");
                args.push(number(value.round));
                args.push(PyBool_FromLong(op.mode == RoundMode::finalization));
            } else if constexpr (std::is_same_v<Op, Compact>) {
                d.str("operation", "compact");
                args.push(number(value.round));
                args.push(number(op.budget.target_input_budget));
                args.push(number(op.budget.reserved_output_tokens));
                args.push(PyBool_FromLong(op.limit_reached));
            } else if constexpr (std::is_same_v<Op, Accept>) {
                d.str("operation", "accept");
                args.push(number(value.round));
                args.push(identity(op.draft.value));
                args.push(PyBool_FromLong(op.mode == RoundMode::finalization));
            } else if constexpr (std::is_same_v<Op, Invoke>) {
                d.str("operation", "invoke");
                args.push(number(value.round));
                args.push(identity(op.batch.value));
                args.push(number(op.position.index));
                args.push(number(op.position.count));
                args.push(number(op.position.sequence));
                args.push(text(op.id.value));
            } else if constexpr (std::is_same_v<Op, SealRound>) {
                d.str("operation", "seal_round");
                args.push(number(value.round));
                if (auto* batch = std::get_if<BatchRef>(&op.round))
                    args.push(identity(batch->value));
                else
                    args.push(Py_NewRef(Py_None));
            } else if constexpr (std::is_same_v<Op, Reply>) {
                d.str("operation", "reply");
                args.push(number(value.round));
                args.push(identity(op.text.value));
                args.push(text("terminal"));
                append_presentation(ctx, args, op.text.source);
            } else if constexpr (std::is_same_v<Op, PresentUpdate>) {
                d.str("operation", "present_update");
                args.push(number(value.round));
                args.push(identity(op.text.value));
                append_presentation(ctx, args, op.text.source);
            } else if constexpr (std::is_same_v<Op, CloseTurn>) {
                d.str("operation", "close_turn");
                args.push(text(name(op.kind)));
                args.push(text(op.reason));
            }
        },
        value.input);
    d.put("args", args.release());
}
inline PyObject* notice(py_backend::context_t& ctx, NoticeValue const& value) {
    Dict d;
    std::visit(
        [&]<class T>(T const& v) {
            if constexpr (std::is_same_v<T, EffectNoticeValue>)
                effect(ctx, d, v);
            else if constexpr (std::is_same_v<T, CancelNoticeValue>) {
                d.str("type", "cancel");
                d.put("owner", owner(v.ticket.owner));
                d.put("sequence", identity(v.ticket.sequence));
            } else if constexpr (std::is_same_v<T, StopNoticeValue>) {
                d.str("type", "stop_latched");
                d.put("owner", owner(v.owner));
            } else if constexpr (std::is_same_v<T, BackgroundNoticeValue>) {
                d.str("type", "background");
                d.put("reference", identity(v.reference));
                std::visit(
                    [&]<class B>(B const& receipt) {
                        if constexpr (std::is_same_v<B, BackgroundAdmitted>) {
                            d.str("status", "admitted");
                            d.put("owner", owner(receipt.owner));
                        } else if constexpr (std::is_same_v<B, BackgroundRefused>) {
                            d.str("status", "refused");
                            d.str("reason",
                                  std::visit([](auto why) { return name(why); }, receipt.reason));
                        } else {
                            d.str("status", "ended");
                            d.put("owner", owner(receipt.owner));
                            d.str("exit", name(receipt.exit));
                            d.put("close",
                                  receipt.close ? close(*receipt.close) : Py_NewRef(Py_None));
                        }
                    },
                    v.receipt);
            } else if constexpr (std::is_same_v<T, TimerReceipt>) {
                d.str("type", "timer");
                d.put("reference", identity(v.identity));
                d.str("status", name(v.disposition));
            } else if constexpr (std::is_same_v<T, OwnerNoticeValue>) {
                d.str("type", "owner_work");
                d.put("attempt", identity(v.attempt));
                std::visit(
                    [&]<class O>(O const& op) {
                        if constexpr (std::is_same_v<O, ScanSources>) {
                            d.str("operation", "scan_sources");
                            d.put("capacity", number(op.capacity));
                        } else if constexpr (std::is_same_v<O, DispatchOwnerEvent>) {
                            d.str("operation", "dispatch_event");
                            d.put("capacity", number(op.capacity));
                            d.put("reference", identity(op.event.reference));
                            d.str("kind", name(op.event.kind));
                        } else {
                            d.str("operation", "timer_callback");
                            d.put("reference", identity(op.reference));
                        }
                    },
                    v.input);
            } else if constexpr (std::is_same_v<T, DiscardOwnerValue>) {
                d.str("type", "discard_owner_event");
                d.put("reference", identity(v.event.reference));
                d.str("kind", name(v.event.kind));
            } else if constexpr (std::is_same_v<T, DiscardTimerValue>) {
                d.str("type", "discard_timer_callback");
                d.put("reference", identity(v.reference));
            } else if constexpr (std::is_same_v<T, ControlClaimValue>) {
                d.str("type", "control_claim");
                d.put("owner", owner(v.owner));
                if (auto* refused = std::get_if<ControlRefused>(&v.receipt)) {
                    d.str("status", "refused");
                    d.str("reason", name(refused->reason));
                } else
                    d.str("status", "claimed");
            } else if constexpr (std::is_same_v<T, ControlReleaseValue>) {
                d.str("type", "control_release");
                d.put("owner", owner(v.owner));
                d.str("status", name(v.disposition));
            } else if constexpr (std::is_same_v<T, UserAdmissionValue>) {
                d.str("type", "user_admission");
                d.put("reference", identity(v.reference));
                switch (v.outcome) {
                case Enqueue::queued:
                    d.str("status", "queued");
                    break;
                case Enqueue::full:
                    d.str("status", "full");
                    break;
                case Enqueue::closed:
                    d.str("status", "closed");
                    break;
                case Enqueue::invalid:
                    d.str("status", "invalid");
                    break;
                case Enqueue::duplicate:
                    d.str("status", "duplicate");
                    break;
                }
            } else if constexpr (std::is_same_v<T, ChangedValue>)
                d.str("type", "changed");
            else if constexpr (std::is_same_v<T, StoppedValue>)
                d.str("type", "stopped");
        },
        value);
    return d.release();
}
}
template <> struct py_backend::converter<::pal::native_v1::live::AdmissionRevision> {
    static PyObject* to(context_t&, ::pal::native_v1::live::AdmissionRevision r) {
        return notice_py_detail::number(r.value);
    }
};
template <> struct py_backend::converter<::pal::native_v1::live::ControlProbe> {
    static optional<::pal::native_v1::live::ControlProbe> from(context_t&, PyObject* raw) {
        using Probe = ::pal::native_v1::live::ControlProbe;
        auto tag = history_py_detail::integer(raw);
        if (!tag || *tag > static_cast<unsigned>(Probe::effects_drained))
            return {};
        return static_cast<Probe>(*tag);
    }
};
template <> struct py_backend::converter<::pal::native_v1::live::ActiveOwnerValue> {
    static PyObject* to(context_t&, ::pal::native_v1::live::ActiveOwnerValue const& value) {
        return value.owner ? notice_py_detail::owner(*value.owner) : Py_NewRef(Py_None);
    }
};
template <> struct py_backend::converter<::pal::native_v1::ControlFacts> {
    static PyObject* to(context_t&, ::pal::native_v1::ControlFacts const& f) {
        return history_py_detail::checked(Py_BuildValue(
            "(KKOOii)", static_cast<unsigned long long>(f.active_turns),
            static_cast<unsigned long long>(f.queued_inputs), f.quiescing ? Py_True : Py_False,
            f.memory_maintenance ? Py_True : Py_False, static_cast<int>(f.activity),
            static_cast<int>(f.busy)));
    }
};
template <> struct py_backend::converter<::pal::native_v1::View> {
    static PyObject* to(context_t&, ::pal::native_v1::View const& view) {
        using namespace notice_py_detail;
        Dict d;
        std::visit(
            [&]<class T>(T const& phase) {
                if constexpr (std::is_same_v<T, Idle>) {
                    d.str("phase", "idle");
                    d.put("owner", Py_NewRef(Py_None));
                } else {
                    d.str("phase", std::is_same_v<T, Running> ? "running" : "finalizing");
                    d.put("owner", owner(phase.owner));
                }
            },
            view.phase);
        List barriers;
        for (auto const& barrier : view.barriers)
            barriers.push(text(barrier));
        d.put("barriers", barriers.release());
        d.put("pending_users", number(view.pending_users));
        d.put("other_work", PyBool_FromLong(view.other_work));
        d.put("pending_owner_events", number(view.pending_owner_events));
        d.put("owner_work_active", PyBool_FromLong(view.owner_work_active));
        d.put("source_scan_pending", PyBool_FromLong(view.source_scan_pending));
        d.put("compaction_active", PyBool_FromLong(view.compaction_active));
        d.put("control_hold", view.control_hold ? owner(*view.control_hold) : Py_NewRef(Py_None));
        d.put("temporary_hold",
              view.temporary_hold ? owner(*view.temporary_hold) : Py_NewRef(Py_None));
        d.put("admission_revision", identity(view.admission_revision));
        d.put("serving", PyBool_FromLong(view.serving));
        d.str("background_admission", name(admission(view, TurnKind::background)));
        return d.release();
    }
};
template <> struct py_backend::converter<::pal::native_v1::live::NoticeBatchValue> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::live::NoticeBatchValue const& batch) {
        notice_py_detail::List values;
        for (auto const& item : batch.notices)
            values.push(notice_py_detail::notice(ctx, item));
        return values.release();
    }
};
}
