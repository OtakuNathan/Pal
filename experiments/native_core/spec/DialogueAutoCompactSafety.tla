---- MODULE DialogueAutoCompactSafety ----
EXTENDS DialoguePhase, Naturals
\* Guard abstraction over the generated ordinary/compact lifecycle.
\* Successful compact joins are distinct from a fresh ordinary submission.
VARIABLES budget, needed, profile, right, installed, durable, reconciled, resumed, stopped, submitted, opaque, verified
vars == <<state,event,budget,needed,profile,right,installed,durable,reconciled,resumed,stopped,submitted,opaque,verified>>
SafetyInit ==
  /\ Init /\ budget \in BOOLEAN /\ needed=FALSE /\ profile=FALSE /\ right=1
  /\ opaque=FALSE /\ verified=FALSE
  /\ installed=FALSE /\ durable=FALSE /\ reconciled=FALSE /\ resumed=FALSE /\ stopped=FALSE /\ submitted=FALSE
Keep == UNCHANGED <<budget,needed,profile,right,installed,durable,reconciled,resumed,stopped,submitted,opaque,verified>>
Opening ==
  /\ Next /\ event' \in {"Restore","Restored","Begin","RecordOpened","SaveOpening","OpeningSaveJoined","PrepareRecord"}
  /\ Keep
Need ==
  /\ state="Preparing" /\ budget /\ ~resumed /\ ~stopped
  /\ Next /\ event'="BudgetCompact" /\ needed'=TRUE
  /\ UNCHANGED <<budget,profile,right,installed,durable,reconciled,resumed,stopped,submitted,opaque,verified>>
Profile ==
  /\ state="NeedsCompact" /\ ~profile /\ ~stopped
  /\ profile'=TRUE /\ UNCHANGED <<state,event,budget,needed,right,installed,durable,reconciled,resumed,stopped,submitted,opaque,verified>>
Bind ==
  /\ state="NeedsCompact" /\ needed /\ profile /\ ~stopped
  /\ Next /\ event'="BindCompact" /\ Keep
Physical ==
  /\ Next /\ event' \in {"MeasureCompact","OpenCompact","ObserveCompact","JoinCompact"}
  /\ Keep
OpaquePath ==
  /\ state="CompactPreparing" /\ Next /\ event'="DriveOpaque"
  /\ opaque'=TRUE
  /\ UNCHANGED <<budget,needed,profile,right,installed,durable,reconciled,resumed,stopped,submitted,verified>>
OpaquePhysical ==
  /\ opaque /\ Next /\ event' \in {"DriveOpaque","ObserveOpaque","JoinOpaque","FinishOpaque"}
  /\ Keep
VerifyOpaque ==
  /\ state="OpaqueDriving" /\ opaque /\ ~verified
  /\ verified'=TRUE
  /\ UNCHANGED <<state,event,budget,needed,profile,right,installed,durable,reconciled,resumed,stopped,submitted,opaque>>
Archive ==
  /\ (~opaque \/ verified)
  /\ Next /\ event'="ArchiveCompact" /\ Keep
Install ==
  /\ state="CompactArchiving" /\ Next /\ event'="SaveCompact"
  /\ installed'=TRUE /\ right'=right
  /\ UNCHANGED <<budget,needed,profile,durable,reconciled,resumed,stopped,submitted,opaque,verified>>
Durable ==
  /\ state="CompactSaving" /\ installed /\ ~durable /\ durable'=TRUE
  /\ UNCHANGED <<state,event,budget,needed,profile,right,installed,reconciled,resumed,stopped,submitted,opaque,verified>>
Reconcile ==
  /\ state="CompactSaving" /\ installed /\ durable
  /\ Next /\ event'="ReconcileCompact" /\ Keep
ArchiveJoin ==
  /\ state="CompactReconciling" /\ ~reconciled /\ reconciled'=TRUE
  /\ UNCHANGED <<state,event,budget,needed,profile,right,installed,durable,resumed,stopped,submitted,opaque,verified>>
Resume ==
  /\ state="CompactReconciling" /\ reconciled /\ durable
  /\ Next /\ event'="ResumeActive" /\ resumed'=TRUE
  /\ UNCHANGED <<budget,needed,profile,right,installed,durable,reconciled,stopped,submitted,opaque,verified>>
Prepare ==
  /\ state="Preparing" /\ (~budget \/ resumed)
  /\ Next /\ event'="Prepared" /\ Keep
Submit ==
  /\ state="Prepared" /\ (~needed \/ resumed) /\ ~stopped
  /\ Next /\ event'="Open" /\ submitted'=TRUE
  /\ UNCHANGED <<budget,needed,profile,right,installed,durable,reconciled,resumed,stopped,opaque,verified>>
Stop ==
  /\ ~stopped /\ ~submitted /\ stopped'=TRUE
  /\ UNCHANGED <<state,event,budget,needed,profile,right,installed,durable,reconciled,resumed,submitted,opaque,verified>>
Failure ==
  /\ Next /\ event' \in {"CloseRecord","AbortActive","Fault"} /\ Keep
SafetyNext == Opening \/ Need \/ Profile \/ Bind \/ Physical \/ OpaquePath \/ OpaquePhysical \/ VerifyOpaque \/ Archive \/ Install \/ Durable \/ Reconcile \/ ArchiveJoin \/ Resume \/ Prepare \/ Submit \/ Stop \/ Failure
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
RealBudget == needed => budget
BoundProfile == state \in {"CompactBinding","CompactPreparing","CompactOpening","CompactObserving","CompactJoining","OpaqueDriving","OpaqueObserving","OpaqueJoining","OpaqueFinishing","CompactArchiving","CompactSaving","CompactReconciling"} => needed /\ profile
SameRight == right=1
ResumedAfterArchive == resumed => installed /\ durable /\ reconciled
NoEarlySubmit == submitted => (~budget \/ resumed) /\ ~stopped
OpaqueVerified == installed /\ opaque => verified
====
