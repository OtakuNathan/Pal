#include "effect_values.hpp"
using namespace pal::native_v1;
using namespace pal::native_v1::live;
#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) && defined(__cpp_exceptions)
#error Typed receipt relation must compile without exceptions
#endif
int main() {
    auto open = terminal_value(Open{}, {Point{Persistence::saved}});
    if (!std::holds_alternative<Point>(open))
        return 1;
    auto wrong = terminal_value(Open{}, {DraftRef{1}});
    if (!std::holds_alternative<Fault>(wrong) || std::get<Fault>(wrong).extent != Extent::uncertain)
        return 2;
    auto generate = terminal_value(Generate{}, {DraftRef{3}});
    if (!std::holds_alternative<Generate::Result>(generate) ||
        std::get<DraftRef>(std::get<Generate::Result>(generate)).value != 3)
        return 3;
    auto malformed = terminal_value(Generate{}, {DraftRef{0}});
    if (!std::holds_alternative<Fault>(malformed))
        return 4;
    auto invoke =
        terminal_value(Invoke{{1}, {"c"}, {0, 1, 0}}, {RecordedResult{{"other"}, true, false}});
    if (!std::holds_alternative<Fault>(invoke))
        return 5;
    auto close = terminal_value(CloseTurn{ExitKind::aborted, "close"},
                                {Fault{FaultKind::transport, Extent::not_applied, "not admitted"}});
    if (!std::holds_alternative<ClosePending>(close.memory) ||
        close.checkpoint != ClosePoint::not_attempted)
        return 6;
    auto unknown = terminal_value(CloseTurn{ExitKind::aborted, "close"},
                                  {Fault{FaultKind::transport, Extent::uncertain, "lost"}});
    if (!std::holds_alternative<CloseUnconfirmed>(unknown.memory) ||
        unknown.checkpoint != ClosePoint::unconfirmed)
        return 7;
    auto batch = terminal_value(Accept{{1}}, {Batch{{2}, {{"a"}, {"a"}}, {}}});
    if (!std::holds_alternative<Fault>(batch))
        return 8;
    auto merge = terminal_value(Interject{{}}, {Merged{1}});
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
}
