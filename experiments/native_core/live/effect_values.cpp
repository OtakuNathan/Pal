#include "effect_values.hpp"
#if defined(PAL_NATIVE_REQUIRE_EFFECT_NOEXCEPT) &&                                                 \
    (defined(__cpp_exceptions) || defined(__EXCEPTIONS))
#error Resident typed receipt relation must compile without exceptions
#endif
namespace pal::native_v1::live {
template Terminal<Open> terminal_value(Open const&, EffectReceiptValue);
template Terminal<OpenBackground> terminal_value(OpenBackground const&, EffectReceiptValue);
template Terminal<Preflight> terminal_value(Preflight const&, EffectReceiptValue);
template Terminal<Interject> terminal_value(Interject const&, EffectReceiptValue);
template Terminal<Generate> terminal_value(Generate const&, EffectReceiptValue);
template Terminal<Compact> terminal_value(Compact const&, EffectReceiptValue);
template Terminal<Accept> terminal_value(Accept const&, EffectReceiptValue);
template Terminal<Invoke> terminal_value(Invoke const&, EffectReceiptValue);
template Terminal<SealRound> terminal_value(SealRound const&, EffectReceiptValue);
template Terminal<PresentUpdate> terminal_value(PresentUpdate const&, EffectReceiptValue);
template Terminal<Reply> terminal_value(Reply const&, EffectReceiptValue);
template Terminal<CloseTurn> terminal_value(CloseTurn const&, EffectReceiptValue);
template OwnerTerminal<ScanSources> terminal_owner_value(ScanSources const&, OwnerReceiptValue);
template OwnerTerminal<DispatchOwnerEvent> terminal_owner_value(DispatchOwnerEvent const&,
                                                                OwnerReceiptValue);
template OwnerTerminal<RunTimerCallback> terminal_owner_value(RunTimerCallback const&,
                                                              OwnerReceiptValue);

}
