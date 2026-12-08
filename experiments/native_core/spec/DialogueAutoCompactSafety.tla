---- MODULE DialogueAutoCompactSafety ----
EXTENDS DialoguePhase, Naturals
\* Guard abstraction over the generated ordinary/compact lifecycle.
\* Successful compact joins are distinct from a fresh ordinary submission.
VARIABLES budget, needed, profile, right, installed, durable, reconciled, resumed, stopped, submitted
vars == <<state,event,budget,needed,profile,right,installed,durable,reconciled,resumed,stopped,submitted>>
SafetyInit ==
  /\ Init /\ budget \in BOOLEAN /\ needed=FALSE /\ profile=FALSE /\ right=1
  /\ installed=FALSE /\ durable=FALSE /\ reconciled=FALSE /\ resumed=FALSE /\ stopped=FALSE /\ submitted=FALSE
Keep == UNCHANGED <<budget,needed,profile,right,installed,durable,reconciled,resumed,stopped,submitted>>
Opening ==
  /\ Next /\ event' \in {"Restore","Restored","Begin","RecordOpened","SaveOpening","OpeningSaveJoined","PrepareRecord"}
  /\ Keep
Need ==
  /\ state="Preparing" /\ budget /\ ~resumed /\ ~stopped
  /\ Next /\ event'="BudgetCompact" /\ needed'=TRUE
  /\ UNCHANGED <<budget,profile,right,installed,durable,reconciled,resumed,stopped,submitted>>
Profile ==
  /\ state="NeedsCompact" /\ ~profile /\ ~stopped
  /\ profile'=TRUE /\ UNCHANGED <<state,event,budget,needed,right,installed,durable,reconciled,resumed,stopped,submitted>>
Bind ==
  /\ state="NeedsCompact" /\ needed /\ profile /\ ~stopped
  /\ Next /\ event'="BindCompact" /\ Keep
Physical ==
  /\ Next /\ event' \in {"MeasureCompact","OpenCompact","ObserveCompact","JoinCompact","ArchiveCompact"}
  /\ Keep
Install ==
  /\ state="CompactArchiving" /\ Next /\ event'="SaveCompact"
  /\ installed'=TRUE /\ right'=right
  /\ UNCHANGED <<budget,needed,profile,durable,reconciled,resumed,stopped,submitted>>
Durable ==
  /\ state="CompactSaving" /\ installed /\ ~durable /\ durable'=TRUE
  /\ UNCHANGED <<state,event,budget,needed,profile,right,installed,reconciled,resumed,stopped,submitted>>
Reconcile ==
  /\ state="CompactSaving" /\ installed /\ durable
  /\ Next /\ event'="ReconcileCompact" /\ Keep
ArchiveJoin ==
  /\ state="CompactReconciling" /\ ~reconciled /\ reconciled'=TRUE
  /\ UNCHANGED <<state,event,budget,needed,profile,right,installed,durable,resumed,stopped,submitted>>
Resume ==
  /\ state="CompactReconciling" /\ reconciled /\ durable
  /\ Next /\ event'="ResumeActive" /\ resumed'=TRUE
  /\ UNCHANGED <<budget,needed,profile,right,installed,durable,reconciled,stopped,submitted>>
Prepare ==
  /\ state="Preparing" /\ (~budget \/ resumed)
  /\ Next /\ event'="Prepared" /\ Keep
Submit ==
  /\ state="Prepared" /\ (~needed \/ resumed) /\ ~stopped
  /\ Next /\ event'="Open" /\ submitted'=TRUE
  /\ UNCHANGED <<budget,needed,profile,right,installed,durable,reconciled,resumed,stopped>>
Stop ==
  /\ ~stopped /\ ~submitted /\ stopped'=TRUE
  /\ UNCHANGED <<state,event,budget,needed,profile,right,installed,durable,reconciled,resumed,submitted>>
Failure ==
  /\ Next /\ event' \in {"CloseRecord","AbortActive","Fault"} /\ Keep
SafetyNext == Opening \/ Need \/ Profile \/ Bind \/ Physical \/ Install \/ Durable \/ Reconcile \/ ArchiveJoin \/ Resume \/ Prepare \/ Submit \/ Stop \/ Failure
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
RealBudget == needed => budget
BoundProfile == state \in {"CompactBinding","CompactPreparing","CompactOpening","CompactObserving","CompactJoining","CompactArchiving","CompactSaving","CompactReconciling"} => needed /\ profile
SameRight == right=1
ResumedAfterArchive == resumed => installed /\ durable /\ reconciled
NoEarlySubmit == submitted => (~budget \/ resumed) /\ ~stopped
====
