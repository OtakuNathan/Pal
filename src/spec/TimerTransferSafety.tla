---- MODULE TimerTransferSafety ----
EXTENDS TimerTransferPhase, Naturals

VARIABLES registry, armPending, callback, receipts, cancelled, closing, joined
vars == <<state,event,registry,armPending,callback,receipts,cancelled,closing,joined>>

SafetyInit ==
  /\ Init /\ registry = TRUE /\ armPending = TRUE
  /\ callback = FALSE /\ receipts = 0 /\ cancelled = FALSE
  /\ closing = FALSE /\ joined = FALSE

Arm ==
  /\ armPending /\ registry /\ ~closing /\ ~cancelled
  /\ Next /\ event' = "Arm"
  /\ armPending' = FALSE
  /\ UNCHANGED <<registry,callback,receipts,cancelled,closing,joined>>

Report ==
  /\ registry /\ Next /\ event' \in {"ReportTerminal","ReportDue"}
  /\ (event' = "ReportDue" => ~closing /\ ~cancelled)
  /\ (state = "Transferred" => closing \/ cancelled)
  /\ receipts' = receipts + 1
  /\ callback' = (event' = "ReportDue")
  /\ registry' = callback'
  /\ UNCHANGED <<armPending,cancelled,closing,joined>>

RetireCallback ==
  /\ callback /\ registry /\ Next /\ event' \in {"TransferCallback","DiscardCallback"}
  /\ (event' = "TransferCallback" => ~closing /\ ~cancelled)
  /\ registry' = FALSE /\ callback' = FALSE
  /\ UNCHANGED <<armPending,receipts,cancelled,closing,joined>>

LateArm ==
  /\ state = "Settled" /\ armPending
  /\ armPending' = FALSE
  /\ UNCHANGED <<state,event,registry,callback,receipts,cancelled,closing,joined>>

Cancel ==
  /\ registry /\ ~cancelled
  /\ cancelled' = TRUE
  /\ UNCHANGED <<state,event,registry,armPending,callback,receipts,closing,joined>>

Shutdown ==
  /\ ~closing /\ closing' = TRUE
  /\ UNCHANGED <<state,event,registry,armPending,callback,receipts,cancelled,joined>>

Join ==
  /\ closing /\ ~joined /\ ~registry /\ ~armPending
  /\ joined' = TRUE
  /\ UNCHANGED <<state,event,registry,armPending,callback,receipts,cancelled,closing>>

SafetySpec == SafetyInit /\ [][Arm \/ Report \/ RetireCallback \/ LateArm \/ Cancel \/ Shutdown \/ Join]_vars
RegistryCoherence == registry = (state # "Settled")
OneReceipt == receipts \in 0..1
ReceiptCoherence == receipts = (IF state \in {"Due","Settled"} THEN 1 ELSE 0)
CallbackAuthority == callback = (state = "Due")
JoinAfterSettlement == joined => (~registry /\ ~armPending /\ receipts = 1)
====
