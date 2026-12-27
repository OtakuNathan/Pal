#include "receipt_validation.hpp"
#ifdef PAL_TEST_RESIDENT_PINS
#include "effect_values.hpp"
#endif
using namespace pal::native_v1;
using namespace pal::native_v1::live;
#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) && defined(__cpp_exceptions)
#error Typed receipt relation must compile without exceptions
#endif
template <class Payloads> int check_receipts() {
    using Protocol = EffectReceipts<Payloads>;
    using Open = typename Payloads::Open;
    using Generate = typename Payloads::Generate;
    using Accept = typename Payloads::Accept;
    using Batch = typename Payloads::Batch;
    using Interject = typename Payloads::Interject;

    auto open = Protocol::terminal_value(Open{}, {Point{Persistence::saved}});
    if (!std::holds_alternative<Point>(open))
        return 1;
    auto wrong = Protocol::terminal_value(Open{}, {DraftRef{1}});
    if (!std::holds_alternative<Fault>(wrong) || std::get<Fault>(wrong).extent != Extent::uncertain)
        return 2;
    auto generate = Protocol::terminal_value(Generate{}, {DraftRef{3}});
    if (!std::holds_alternative<typename Generate::Result>(generate) ||
        std::get<DraftRef>(std::get<typename Generate::Result>(generate)).value != 3)
        return 3;
    auto malformed = Protocol::terminal_value(Generate{}, {DraftRef{0}});
    if (!std::holds_alternative<Fault>(malformed))
        return 4;
    auto invoke = Protocol::terminal_value(Invoke{{1}, {"c"}, {0, 1, 0}},
                                           {RecordedResult{{"other"}, true, false}});
    if (!std::holds_alternative<Fault>(invoke))
        return 5;
    auto close = Protocol::terminal_value(
        CloseTurn{ExitKind::aborted, "close"},
        {Fault{FaultKind::transport, Extent::not_applied, "not admitted"}});
    if (!std::holds_alternative<ClosePending>(close.memory) ||
        close.checkpoint != ClosePoint::not_attempted)
        return 6;
    auto unknown =
        Protocol::terminal_value(CloseTurn{ExitKind::aborted, "close"},
                                 {Fault{FaultKind::transport, Extent::uncertain, "lost"}});
    if (!std::holds_alternative<CloseUnconfirmed>(unknown.memory) ||
        unknown.checkpoint != ClosePoint::unconfirmed)
        return 7;
    auto batch = Protocol::terminal_value(Accept{{1}}, {Batch{{2}, {{"a"}, {"a"}}, {}}});
    if (!std::holds_alternative<Fault>(batch))
        return 8;
    auto merge = Protocol::terminal_value(Interject{{}}, {Merged{1}});
    if (!std::holds_alternative<Fault>(merge))
        return 9;
    auto scan = terminal_owner_value(ScanSources{1},
                                     {OwnerEventBatch{{{1, OwnerEventKind::user}}, false, false}});
    if (!std::holds_alternative<OwnerEventBatch>(scan))
        return 10;
    auto excessive = terminal_owner_value(
        ScanSources{0}, {OwnerEventBatch{{{1, OwnerEventKind::user}}, false, false}});
    if (!std::holds_alternative<Fault>(excessive))
        return 11;
    auto wrong_owner =
        terminal_owner_value(RunTimerCallback{1}, {OwnerEventBatch{{}, false, false}});
    if (!std::holds_alternative<Fault>(wrong_owner))
        return 12;
    auto confirmed = Protocol::terminal_value(
        Accept{{4}}, {Batch{{6}, {{"first"}, {"second"}}, {}}, DraftRef{4}});
    if (!std::holds_alternative<typename Accept::Result>(confirmed) ||
        !std::holds_alternative<Batch>(std::get<typename Accept::Result>(confirmed)) ||
        std::get<Batch>(std::get<typename Accept::Result>(confirmed)).ordered_calls.size() != 2 ||
        std::get<Batch>(std::get<typename Accept::Result>(confirmed)).ordered_calls[1].value !=
            "second")
        return 13;
    auto unrelated =
        Protocol::terminal_value(Accept{{4}}, {Batch{{6}, {{"first"}}, {}}, DraftRef{5}});
    if (!std::holds_alternative<Fault>(unrelated) ||
        std::get<Fault>(unrelated).extent != Extent::uncertain)
        return 14;
    auto misbound = Protocol::terminal_value(Generate{}, {DraftRef{5}, DraftRef{5}});
    if (!std::holds_alternative<Fault>(misbound))
        return 15;
    auto applied = Protocol::terminal_value(Interject{{{"queued", "text", "route"}}}, {Merged{1}});
    if (!std::holds_alternative<Merged>(applied) ||
        std::get<Merged>(applied).acknowledged_prefix != 1)
        return 16;
    auto pending =
        Protocol::terminal_value(CloseTurn{ExitKind::aborted, "no checkpoint"},
                                 {CloseReceipt{ClosePending{}, ClosePoint::not_attempted, {}}});
    if (!std::holds_alternative<ClosePending>(pending.memory) ||
        std::get<ClosePending>(pending.memory).reason != "no checkpoint")
        return 17;
    auto unresolved = Protocol::terminal_value(
        CloseTurn{ExitKind::aborted, "fallback"},
        {CloseReceipt{CloseUnconfirmed{"original"}, ClosePoint::unconfirmed, {}}});
    if (!std::holds_alternative<CloseUnconfirmed>(unresolved.memory) ||
        std::get<CloseUnconfirmed>(unresolved.memory).reason != "original")
        return 18;
    auto bad_fault = terminal_owner_value(
        ScanSources{1}, {Fault{FaultKind::transport, static_cast<Extent>(99), "invalid extent"}});
    if (!std::holds_alternative<Fault>(bad_fault) ||
        std::get<Fault>(bad_fault).extent != Extent::uncertain ||
        std::get<Fault>(bad_fault).kind != FaultKind::schema)
        return 19;
    auto tool_failure =
        Protocol::terminal_value(Invoke{{1}, {"id"}, {0, 1, 0}},
                                 {RecordedResult{{"id"}, false, true, ToolLoopAdvice::finalize}});
    if (!std::holds_alternative<RecordedResult>(tool_failure) ||
        std::get<RecordedResult>(tool_failure).tool_ok ||
        !std::get<RecordedResult>(tool_failure).stop_after_batch ||
        std::get<RecordedResult>(tool_failure).advice != ToolLoopAdvice::finalize)
        return 20;
    return 0;
}

int main() {
    using Inline = EffectPayloads<std::monostate, std::monostate>;
    if (int failed = check_receipts<Inline>())
        return failed;
#ifdef PAL_TEST_RESIDENT_PINS
    if (int failed = check_receipts<ResidentPayloads>())
        return 30 + failed;
#endif
}
