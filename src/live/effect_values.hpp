#pragma once
#include "pal_native/effects.hpp"
#include "pal_native/owner_work.hpp"
#include "receipt_validation.hpp"

namespace pal::native_v1::live {
using ResidentReceipts = EffectReceipts<ResidentPayloads>;
using ReceiptVariant = ResidentReceipts::ReceiptVariant;
using EffectReceiptValue = ResidentReceipts::EffectReceiptValue;
extern template Terminal<Open> ResidentReceipts::terminal_value(Open, EffectReceiptValue);
extern template Terminal<OpenBackground> ResidentReceipts::terminal_value(OpenBackground,
                                                                          EffectReceiptValue);
extern template Terminal<Preflight> ResidentReceipts::terminal_value(Preflight, EffectReceiptValue);
extern template Terminal<Interject> ResidentReceipts::terminal_value(Interject, EffectReceiptValue);
extern template Terminal<Generate> ResidentReceipts::terminal_value(Generate, EffectReceiptValue);
extern template Terminal<Compact> ResidentReceipts::terminal_value(Compact, EffectReceiptValue);
extern template Terminal<Accept> ResidentReceipts::terminal_value(Accept, EffectReceiptValue);
extern template Terminal<Invoke> ResidentReceipts::terminal_value(Invoke, EffectReceiptValue);
extern template Terminal<SealRound> ResidentReceipts::terminal_value(SealRound, EffectReceiptValue);
extern template Terminal<PresentUpdate> ResidentReceipts::terminal_value(PresentUpdate,
                                                                         EffectReceiptValue);
extern template Terminal<Reply> ResidentReceipts::terminal_value(Reply, EffectReceiptValue);
extern template Terminal<CloseTurn> ResidentReceipts::terminal_value(CloseTurn, EffectReceiptValue);

extern template OwnerTerminal<ScanSources> terminal_owner_value(ScanSources, OwnerReceiptValue);
extern template OwnerTerminal<DispatchOwnerEvent> terminal_owner_value(DispatchOwnerEvent,
                                                                       OwnerReceiptValue);
extern template OwnerTerminal<RunTimerCallback> terminal_owner_value(RunTimerCallback,
                                                                     OwnerReceiptValue);

}
