---- MODULE PluginManagementSafety ----
EXTENDS PluginManagementPhase, Naturals
\* Human management of one plugin. Physical callbacks and preference
\* writes give detached receipts; this models only their ordering.
\* Deferred preference commit covers first-party plugins and installed channels.
VARIABLES mode, deferred, existing, simple, seq, receipt, detached, staged, attachOK, attachFailed,
          restoreEvidence, committed, disabled, success, closed, priorState, priorSeq, priorClosed, last
vars == <<state,event,mode,deferred,existing,simple,seq,receipt,detached,staged,attachOK,attachFailed,
          restoreEvidence,committed,disabled,success,closed,priorState,priorSeq,priorClosed,last>>
SafetyInit ==
  /\ Init /\ mode \in {"reload","enable","disable"} /\ deferred \in BOOLEAN /\ existing \in BOOLEAN /\ simple \in BOOLEAN
  /\ seq=0 /\ receipt=0 /\ detached=FALSE /\ staged=FALSE /\ attachOK=FALSE /\ attachFailed=FALSE
  /\ restoreEvidence=0 /\ committed=FALSE /\ disabled=FALSE /\ success=FALSE /\ closed=FALSE
  /\ priorState=state /\ priorSeq=0 /\ priorClosed=FALSE /\ last="init"
Start ==
  /\ state="Start" /\ Next
  /\ event'=CASE mode="enable" -> "Stage" [] existing -> "Detach" [] mode="reload" -> "Attach" [] OTHER -> "Disable"
  /\ seq'=1 /\ last'="start"
  /\ UNCHANGED <<receipt,detached,staged,attachOK,attachFailed,restoreEvidence,committed,disabled,success,closed>>
Detach ==
  /\ state="Detach"
  /\ ( ( /\ Next /\ event'="Finish" /\ UNCHANGED detached )
       \/ ( /\ Next /\ event'=(IF mode="reload" THEN "Attach" ELSE "Disable") /\ detached'=TRUE ) )
  /\ UNCHANGED <<staged,attachOK,attachFailed,restoreEvidence,committed,disabled,success>>
Stage ==
  /\ state="StageEnable"
  /\ ( ( /\ Next /\ event'="Finish" /\ UNCHANGED staged )
       \/ ( /\ Next /\ event'=(IF deferred /\ simple THEN "Commit" ELSE "Attach") /\ staged'=TRUE ) )
  /\ UNCHANGED <<detached,attachOK,attachFailed,restoreEvidence,committed,disabled,success>>
Attach ==
  /\ state="Attach"
  /\ ( ( /\ mode="reload" /\ Next /\ event'="Finish"
          /\ attachOK' \in BOOLEAN /\ success'=attachOK' /\ attachFailed'=~attachOK' )
       \/ ( /\ mode="enable" /\ Next /\ event'="Restore"
             /\ attachFailed'=TRUE /\ UNCHANGED <<attachOK,success>> )
       \/ ( /\ mode="enable" /\ Next /\ event'=(IF deferred THEN "Commit" ELSE "Finish")
             /\ attachOK'=TRUE /\ success'=~deferred /\ UNCHANGED attachFailed ) )
  /\ UNCHANGED <<detached,staged,restoreEvidence,committed,disabled>>
Restore ==
  /\ state="RestoreEnable" /\ Next /\ event'="Finish"
  /\ restoreEvidence' \in 1..2
  /\ UNCHANGED <<detached,staged,attachOK,attachFailed,committed,disabled,success>>
Commit ==
  /\ state="CommitEnable" /\ Next /\ event'="Finish"
  /\ committed' \in BOOLEAN /\ success'=committed'
  /\ UNCHANGED <<detached,staged,attachOK,attachFailed,restoreEvidence,disabled>>
Disable ==
  /\ state="DisableWrite" /\ Next /\ event'="Finish"
  /\ disabled' \in BOOLEAN /\ success'=disabled'
  /\ UNCHANGED <<detached,staged,attachOK,attachFailed,restoreEvidence,committed>>
Settle ==
  /\ ~closed /\ state \notin {"Start","Done"}
  /\ receipt' \in 0..7 /\ receipt'=seq
  /\ (Detach \/ Stage \/ Attach \/ Restore \/ Commit \/ Disable)
  /\ seq'=seq+1 /\ last'="settle" /\ UNCHANGED closed
\* A new snapshot can report current policy, never a prior COMMIT.
Observe ==
  /\ ~closed /\ state \in {"CommitEnable","DisableWrite"}
  /\ receipt' = seq
  /\ ( ( /\ Next /\ event'="Finish" /\ seq'=seq+1 /\ last'="observed" /\ success'=FALSE )
       \/ ( /\ last'="unreadable" /\ UNCHANGED <<state,event,seq,success>> ) )
  /\ UNCHANGED <<detached,staged,attachOK,attachFailed,restoreEvidence,committed,disabled,closed>>
Refuse ==
  /\ state \notin {"Start","Done"} /\ receipt' \in 0..7 /\ receipt'#seq
  /\ last'="refuse"
  /\ UNCHANGED <<state,event,seq,detached,staged,attachOK,attachFailed,restoreEvidence,committed,disabled,success,closed>>
Unconfirmed == state \in {"StageEnable","RestoreEnable","CommitEnable","DisableWrite"} \/ (state="Attach" /\ mode="enable")
Close ==
  /\ ~closed /\ ~Unconfirmed
  /\ ( (state="Done" /\ UNCHANGED <<state,event>>) \/ (Next /\ event'="Abort") )
  /\ closed'=TRUE /\ last'="close"
  /\ UNCHANGED <<seq,receipt,detached,staged,attachOK,attachFailed,restoreEvidence,committed,disabled,success>>
SafetyNext ==
  /\ (Start \/ Settle \/ Observe \/ Refuse \/ Close) /\ UNCHANGED <<mode,deferred,existing,simple>>
  /\ priorState'=state /\ priorSeq'=seq /\ priorClosed'=closed
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
ExactReceipt == last="settle" => receipt=priorSeq /\ seq=priorSeq+1
RefusalPreserves == last="refuse" => state=priorState /\ seq=priorSeq
ReloadAfterCleanup == mode="reload" /\ existing /\ (state="Attach" \/ attachOK \/ attachFailed) => detached
DisableAfterCleanup == mode="disable" /\ existing /\ (state="DisableWrite" \/ disabled) => detached
StagedBeforeEnable == mode="enable" /\ state \in {"Attach","RestoreEnable","CommitEnable"} => staged
RestoreAfterFailedAttach == mode="enable" /\ state="Done" /\ attachFailed => restoreEvidence>0 /\ ~success
CommitAfterSuccess == committed => staged /\ deferred /\ (attachOK \/ simple) /\ ~attachFailed
WriteReceipt == last="settle" => (priorState="CommitEnable" => success=committed) /\ (priorState="DisableWrite" => success=disabled)
ObservedIsNotCommit == last="observed" => state="Done" /\ receipt=priorSeq /\ seq=priorSeq+1 /\ ~success /\ ~committed /\ ~disabled
UnreadableRetainsAttempt == last="unreadable" => state=priorState /\ seq=priorSeq /\ ~closed
NoUnknownAbort == closed => priorState \notin {"StageEnable","RestoreEnable","CommitEnable","DisableWrite"} /\ ~(mode="enable" /\ priorState="Attach")
NoLateCallback == priorClosed => closed /\ state=priorState /\ seq=priorSeq
====
