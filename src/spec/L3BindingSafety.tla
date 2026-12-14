---- MODULE L3BindingSafety ----
EXTENDS L3BindingPhase, Naturals
VARIABLES serial, mount, mountEpoch, operation, pin, target, selected,
          admission, attempt, attemptMount, success, catalogOK, repositoryOK, backendOK,
          previousOperation, previousMount, previousSelected, last
vars == <<state,event,serial,mount,mountEpoch,operation,pin,target,selected,
          admission,attempt,attemptMount,success,catalogOK,repositoryOK, backendOK,
          previousOperation,previousMount,previousSelected,last>>

SafetyInit ==
  /\ Init /\ serial=0 /\ mount=1 /\ mountEpoch=1
  /\ operation=0 /\ pin=0 /\ target=1 /\ selected=0
  /\ admission=FALSE /\ attempt=0 /\ attemptMount=0
  /\ success=FALSE /\ catalogOK=FALSE /\ repositoryOK=FALSE /\ backendOK=FALSE
  /\ previousOperation=0 /\ previousMount=1 /\ previousSelected=0 /\ last="init"

BeginBinding ==
  /\ Next /\ event'="Begin"
  /\ serial<2 /\ mount#0
  /\ admission' \in BOOLEAN /\ admission'=TRUE
  /\ serial'=serial+1 /\ operation'=serial' /\ pin'=mount
  /\ target' \in 1..2 /\ last'="begin"
  /\ UNCHANGED <<mount,mountEpoch,selected,attempt,attemptMount,success,catalogOK,repositoryOK,backendOK>>

SettleBinding ==
  /\ state="Binding"
  /\ attempt' \in 1..3 /\ attempt'=operation
  /\ attemptMount' \in 1..3 /\ attemptMount'=pin
  /\ success' \in BOOLEAN /\ catalogOK' \in BOOLEAN /\ repositoryOK' \in BOOLEAN /\ backendOK' \in BOOLEAN
  /\ Next /\ event'=IF success' /\ catalogOK' /\ repositoryOK' /\ backendOK' THEN "Commit" ELSE "Abort"
  /\ selected'=IF event'="Commit" THEN target ELSE selected
  /\ operation'=0 /\ pin'=0 /\ last'="settle"
  /\ UNCHANGED <<serial,mount,mountEpoch,target,admission>>

StaleReceipt ==
  /\ state="Binding"
  /\ attempt' \in 1..3 /\ attemptMount' \in 1..3
  /\ (attempt'#operation \/ attemptMount'#pin)
  /\ last'="stale"
  /\ UNCHANGED <<state,event,serial,mount,mountEpoch,operation,pin,target,selected,
                 admission,success,catalogOK,repositoryOK,backendOK>>

Withdraw ==
  /\ state="Idle" /\ mount#0 /\ mount'=0 /\ last'="withdraw"
  /\ UNCHANGED <<state,event,serial,mountEpoch,operation,pin,target,selected,
                 admission,attempt,attemptMount,success,catalogOK,repositoryOK,backendOK>>

Reclaim ==
  /\ state="Idle" /\ mount=0 /\ mountEpoch<2
  /\ mountEpoch'=mountEpoch+1 /\ mount'=mountEpoch' /\ last'="reclaim"
  /\ UNCHANGED <<state,event,serial,operation,pin,target,selected,
                 admission,attempt,attemptMount,success,catalogOK,repositoryOK,backendOK>>

SafetyNext ==
  /\ (BeginBinding \/ SettleBinding \/ StaleReceipt \/ Withdraw \/ Reclaim)
  /\ previousOperation'=operation /\ previousMount'=mount /\ previousSelected'=selected

SafetySpec == SafetyInit /\ [][SafetyNext]_vars
BindingType == TypeOK /\ serial \in 0..2 /\ mount \in 0..2 /\ operation \in 0..2 /\ selected \in 0..2
PendingExact ==
  /\ (state="Binding") = (operation#0)
  /\ state="Binding" => pin=mount /\ pin#0 /\ admission
SettlementExact == last="settle" => attempt=previousOperation /\ attemptMount=previousMount
CommitEvidence == last="settle" /\ event="Commit" => success /\ catalogOK /\ repositoryOK /\ backendOK
SelectionExact ==
  /\ last="settle" /\ event="Commit" => selected=target
  /\ (last#"settle" \/ event#"Commit") => selected=previousSelected
StalePreserved == last="stale" => operation=previousOperation /\ mount=previousMount
====
