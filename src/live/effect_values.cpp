#include "effect_values.hpp"
#if defined(PAL_NATIVE_REQUIRE_EFFECT_NOEXCEPT) &&                                                 \
    (defined(__cpp_exceptions) || defined(__EXCEPTIONS))
#error Resident typed receipt relation must compile without exceptions
#endif
namespace pal::native_v1::live {
template Terminal<Open> ResidentReceipts::terminal_value(Open, EffectReceiptValue);
template Terminal<OpenBackground> ResidentReceipts::terminal_value(OpenBackground,
                                                                   EffectReceiptValue);
template Terminal<Preflight> ResidentReceipts::terminal_value(Preflight, EffectReceiptValue);
template Terminal<Interject> ResidentReceipts::terminal_value(Interject, EffectReceiptValue);
template Terminal<Generate> ResidentReceipts::terminal_value(Generate, EffectReceiptValue);
template Terminal<Compact> ResidentReceipts::terminal_value(Compact, EffectReceiptValue);
template Terminal<Accept> ResidentReceipts::terminal_value(Accept, EffectReceiptValue);
template Terminal<Invoke> ResidentReceipts::terminal_value(Invoke, EffectReceiptValue);
template Terminal<SealRound> ResidentReceipts::terminal_value(SealRound, EffectReceiptValue);
template Terminal<PresentUpdate> ResidentReceipts::terminal_value(PresentUpdate,
                                                                  EffectReceiptValue);
template Terminal<Reply> ResidentReceipts::terminal_value(Reply, EffectReceiptValue);
template Terminal<CloseTurn> ResidentReceipts::terminal_value(CloseTurn, EffectReceiptValue);
template OwnerTerminal<ScanSources> terminal_owner_value(ScanSources, OwnerReceiptValue);
template OwnerTerminal<DispatchOwnerEvent> terminal_owner_value(DispatchOwnerEvent,
                                                                OwnerReceiptValue);
template OwnerTerminal<RunTimerCallback> terminal_owner_value(RunTimerCallback, OwnerReceiptValue);

}
