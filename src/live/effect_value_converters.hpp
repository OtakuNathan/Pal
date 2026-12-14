#pragma once
namespace portal {
template <> struct py_backend::converter<::pal::native_v1::live::EffectReceiptValue> {
    static optional<::pal::native_v1::live::EffectReceiptValue> from(context_t& ctx,
                                                                     PyObject* value) {
        using namespace ::pal::native_v1;
        using namespace ::pal::native_v1::live;
        using namespace catalog_py_detail;
        if (!tuple(value, 2))
            return {};
        auto tag = history_py_detail::integer(PyTuple_GET_ITEM(value, 0));
        auto* fields = PyTuple_GET_ITEM(value, 1);
        if (!tag || !PyTuple_CheckExact(fields))
            return {};
        auto size = PyTuple_GET_SIZE(fields);
        auto at = [&](Py_ssize_t i) { return PyTuple_GET_ITEM(fields, i); };
        auto integer = [&](Py_ssize_t i) { return history_py_detail::integer(at(i)); };
        auto string = [&](Py_ssize_t i) { return text(ctx, at(i)); };
        auto flag = [&](Py_ssize_t i) -> optional<bool> {
            if (!PyBool_Check(at(i)))
                return {};
            return optional<bool>(at(i) == Py_True);
        };
        auto make = [](auto item, std::optional<DraftRef> draft = {}) {
            return optional<EffectReceiptValue>(
                EffectReceiptValue{ReceiptVariant(std::move(item)), draft});
        };
        switch (*tag) {
        case 0: {
            if (size != 3)
                return {};
            auto kind = integer(0), extent = integer(1);
            auto diagnostic = string(2);
            if (!kind || !extent || !diagnostic || *kind > 8 || *extent > 2)
                return {};
            return make(Fault{static_cast<FaultKind>(*kind), static_cast<Extent>(*extent),
                              std::move(*diagnostic)});
        }
        case 1: {
            if (size != 1)
                return {};
            auto point = integer(0);
            if (!point || *point > 2)
                return {};
            return make(Point{static_cast<Persistence>(*point)});
        }
        case 2:
            if (size == 0)
                return make(Prepared{});
            return {};
        case 3: {
            if (size != 2)
                return {};
            auto input = integer(0), output = integer(1);
            if (!input || !output)
                return {};
            return make(NeedsCompaction{*input, *output});
        }
        case 4:
        case 5:
        case 6:
        case 8:
        case 10: {
            if (size != 1)
                return {};
            auto id = integer(0);
            if (!id)
                return {};
            if (*tag == 4)
                return make(TerminalFailure{TextRef{*id}});
            if (*tag == 5) {
                if (*id > std::numeric_limits<std::size_t>::max())
                    return {};
                return make(Merged{static_cast<std::size_t>(*id)});
            }
            if (*tag == 6)
                return make(DraftRef{*id});
            if (*tag == 8)
                return make(CompactionRefused{TextRef{*id}});
            return make(Answer{TextRef{*id}});
        }
        case 7:
            if (size == 0)
                return make(CompactionInstalled{});
            return {};
        case 9: {
            if (size != 3)
                return {};
            auto handle = integer(0), mid = integer(2);
            auto calls = catalog_py_detail::strings(ctx, at(1));
            if (!handle || !mid || !calls)
                return {};
            Batch batch{BatchRef{*handle}, {}, {}};
            batch.ordered_calls.reserve(calls->size());
            for (auto& call : *calls)
                batch.ordered_calls.push_back(CallId{std::move(call)});
            if (*mid)
                batch.mid_text = MidTextRef{*mid};
            return make(std::move(batch));
        }
        case 17:
        case 18: {
#if defined(PAL_NATIVE_HISTORY_PAYLOAD) || defined(PAL_NATIVE_MODEL_SERVICE)
            auto invalid = [&] {
                return make(Fault{FaultKind::schema, Extent::uncertain,
                                  "invalid accepted native response pin"});
            };
            if (size != 3)
                return invalid();
            auto handle = integer(0);
            auto response = converter<ir::ResponseRef>::from(ctx, at(1));
            if (!handle || !*handle || !response || !(*response)->message.replay ||
                (*response)->message.role != ir::Role::assistant ||
                (*response)->message.state != ir::State::complete)
                return invalid();
            Batch batch{BatchRef{*handle}, {}, {}};
            std::size_t bytes = 0;
            for (auto const& part : (*response)->message.parts) {
                if (auto* call = std::get_if<ir::ToolCall>(&part))
                    batch.ordered_calls.push_back(CallId{call->call_id});
                else if (auto* text = std::get_if<ir::Text>(&part))
                    bytes += text->text.size();
            }
            if (*tag == 18) {
                if (!PyBool_Check(at(2)))
                    return invalid();
                if (batch.ordered_calls.empty())
                    return make(Answer{TextRef { *handle, { std::move(*response), bytes } }});
                if (bytes || at(2) == Py_True)
                    batch.mid_text = MidTextRef{*handle, { std::move(*response), bytes }};
                return make(std::move(batch), DraftRef{*handle});
            } else {
                auto mid = integer(2);
                if (!mid)
                    return invalid();
                if (*mid)
                    batch.mid_text = MidTextRef{*mid};
            }
            return make(std::move(batch));
#else
            return make(Fault{FaultKind::unsupported, Extent::uncertain,
                              "native response pins unavailable"});
#endif
        }
        case 11: {
            if (size != 3 && size != 4)
                return {};
            auto id = string(0);
            auto ok = flag(1), stop = flag(2);
            auto finalize = size == 4 ? flag(3) : optional<bool>{false};
            if (!id || !ok || !stop || !finalize)
                return {};
            return make(RecordedResult{CallId{std::move(*id)}, *ok, *stop,
                                       *finalize ? ToolLoopAdvice::finalize
                                                 : ToolLoopAdvice::continue_loop});
        }
        case 12:
            if (size == 0)
                return make(UpdatePresented{});
            return {};
        case 13:
        case 14:
        case 15: {
            if (size != 1)
                return {};
            auto id = string(0);
            if (!id)
                return {};
            if (*tag == 13)
                return make(OutboxAccepted{std::move(*id)});
            if (*tag == 14)
                return make(StreamAccepted{std::move(*id)});
            return make(DeliveryRejected{std::move(*id)});
        }
        case 16: {
            if (size != 3)
                return {};
            auto memory = integer(0), point = integer(1);
            if (!memory || !point || *memory > 2 || *point > 3)
                return {};
            CloseReceipt result{MemoryClosed{}, static_cast<ClosePoint>(*point), std::nullopt};
            auto* diag = at(2);
            if (diag != Py_None) {
                if (!tuple(diag, 2))
                    return {};
                auto kind = history_py_detail::integer(PyTuple_GET_ITEM(diag, 0));
                auto detail = text(ctx, PyTuple_GET_ITEM(diag, 1));
                if (!kind || !detail || *kind > 8)
                    return {};
                result.diagnostic =
                    CloseDiagnostic{static_cast<FaultKind>(*kind), std::move(*detail)};
            }
            auto reason = result.diagnostic ? result.diagnostic->diagnostic : std::string{};
            if (*memory == 1)
                result.memory = ClosePending{std::move(reason)};
            if (*memory == 2)
                result.memory = CloseUnconfirmed{std::move(reason)};
            return make(std::move(result));
        }
        default:
            return {};
        }
    }
};
template <> struct py_backend::converter<::pal::native_v1::live::OwnerReceiptValue> {
    static optional<::pal::native_v1::live::OwnerReceiptValue> from(context_t& ctx,
                                                                    PyObject* value) {
        using namespace ::pal::native_v1;
        using namespace ::pal::native_v1::live;
        using namespace catalog_py_detail;
        if (!tuple(value, 2))
            return {};
        auto tag = history_py_detail::integer(PyTuple_GET_ITEM(value, 0));
        auto* fields = PyTuple_GET_ITEM(value, 1);
        if (!tag || !PyTuple_CheckExact(fields))
            return {};
        auto make = [](auto item) {
            return optional<OwnerReceiptValue>(OwnerReceiptValue{std::move(item)});
        };
        auto batch = [](PyObject* fields) -> optional<OwnerEventBatch> {
            if (!tuple(fields, 3))
                return {};
            auto* events = PyTuple_GET_ITEM(fields, 0);
            auto* more = PyTuple_GET_ITEM(fields, 1);
            auto* users = PyTuple_GET_ITEM(fields, 2);
            if (!PyTuple_CheckExact(events) || !PyBool_Check(more) || !PyBool_Check(users))
                return {};
            OwnerEventBatch result{{}, more == Py_True, users == Py_True};
            auto n = PyTuple_GET_SIZE(events);
            result.events.reserve(static_cast<std::size_t>(n));
            for (Py_ssize_t i = 0; i < n; ++i) {
                auto* e = PyTuple_GET_ITEM(events, i);
                if (!tuple(e, 2))
                    return {};
                auto reference = history_py_detail::integer(PyTuple_GET_ITEM(e, 0));
                auto kind = history_py_detail::integer(PyTuple_GET_ITEM(e, 1));
                if (!reference || !kind || !*reference || *kind > 2)
                    return {};
                result.events.push_back({*reference, static_cast<OwnerEventKind>(*kind)});
            }
            return result;
        };
        switch (*tag) {
        case 0: {
            auto decoded = py_backend::converter<EffectReceiptValue>::from(ctx, value);
            if (!decoded)
                return {};
            if (auto* fault = std::get_if<Fault>(&decoded->value))
                return make(std::move(*fault));
            return {};
        }
        case 1: {
            auto result = batch(fields);
            if (!result)
                return {};
            return make(std::move(*result));
        }
        case 2: {
            if (!tuple(fields, 2))
                return {};
            auto disposition = history_py_detail::integer(PyTuple_GET_ITEM(fields, 0));
            auto derived = batch(PyTuple_GET_ITEM(fields, 1));
            if (!disposition || *disposition > 2 || !derived)
                return {};
            return make(OwnerDispatchResult{static_cast<OwnerDispatchDisposition>(*disposition),
                                            std::move(*derived)});
        }
        case 3:
            if (tuple(fields, 0))
                return make(OwnerTimerResult{});
            return {};
        default:
            return {};
        }
    }
};

}
