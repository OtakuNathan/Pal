---- MODULE ResidentResetCommitSafety ----
EXTENDS ResidentResetCommit
\* Actual archive/journal receipts, rather than a caller's request, authorize
\* the next edge. Head identity may externally change after the old guard.
\* Unknown publication extent deliberately supplies no adoption receipt.
VARIABLES head, evidence, joined, published, ready
vars == <<state,event,head,evidence,joined,published,ready>>
SafetyInit ==
  /\ Init /\ head="old"
  /\ evidence=[source |-> FALSE, prior |-> FALSE, stage |-> FALSE, target |-> FALSE,
                saved |-> FALSE, cas |-> FALSE, unknown |-> FALSE,
                checked |-> FALSE, attempted |-> FALSE, reconciled |-> FALSE]
  /\ joined=FALSE /\ published=FALSE /\ ready=FALSE
Guard ==
  /\ state="New" /\ head="old" /\ Next /\ event'="Guard"
  /\ evidence'=[evidence EXCEPT !.source=TRUE]
  /\ UNCHANGED <<head,joined,published,ready>>
Prior ==
  /\ state="Guarded" /\ head="old" /\ Next /\ event'="Prior"
  /\ evidence'=[evidence EXCEPT !.prior=TRUE]
  /\ UNCHANGED <<head,joined,published,ready>>
Stage ==
  /\ state="PriorJoined" /\ Next /\ event'="Stage"
  /\ \E receipt \in BOOLEAN:
       /\ receipt /\ evidence'=[evidence EXCEPT !.stage=receipt]
  /\ UNCHANGED <<head,joined,published,ready>>
Target ==
  /\ state="Staged" /\ Next /\ event'="Target"
  /\ \E receipt \in BOOLEAN:
       /\ receipt /\ evidence'=[evidence EXCEPT !.target=receipt]
  /\ UNCHANGED <<head,joined,published,ready>>
External ==
  /\ state \in {"PriorJoined","Staged","Targeted","Committed","Done","Failed"}
  /\ head#"foreign" /\ head'="foreign"
  /\ UNCHANGED <<state,event,evidence,joined,published,ready>>
Commit ==
  /\ state="Targeted" /\ head="old" /\ Next /\ event'="Commit"
  /\ head'="new" /\ evidence'=[evidence EXCEPT !.saved=TRUE, !.cas=(head="old")]
  /\ UNCHANGED <<joined,published,ready>>
Unknown ==
  /\ state="Targeted" /\ head="old" /\ Next /\ event'="Fail"
  /\ head' \in {"old","new"} /\ evidence'=[evidence EXCEPT !.unknown=TRUE]
  /\ UNCHANGED <<joined,published,ready>>
Reconcile ==
  /\ state="Committed" /\ head="new" /\ Next /\ event'="Reconcile"
  /\ evidence'=[evidence EXCEPT !.checked=(head="new"), !.attempted=TRUE, !.reconciled=TRUE]
  /\ UNCHANGED <<head,joined,published,ready>>
ReconcileFailed ==
  /\ state="Committed" /\ head="new" /\ Next /\ event'="Fail"
  /\ evidence'=[evidence EXCEPT !.checked=(head="new"), !.attempted=TRUE]
  /\ UNCHANGED <<head,joined,published,ready>>
Fail ==
  /\ Next /\ event'="Fail" /\ UNCHANGED <<head,evidence,joined,published,ready>>
Take ==
  /\ state \in {"Done","Failed"} /\ ~joined /\ joined'=TRUE
  /\ published'=(evidence.saved /\ evidence.checked /\ evidence.attempted)
  /\ ready'=(published' /\ evidence.reconciled /\ state="Done")
  /\ UNCHANGED <<state,event,head,evidence>>
SafetyNext == Guard \/ Prior \/ Stage \/ Target \/ External \/ Commit \/ Unknown \/ Reconcile \/ ReconcileFailed \/ Fail \/ Take
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
StageEvidence == state \in {"Staged","Targeted","Committed","Done"} => evidence.stage
TargetEvidence == state \in {"Targeted","Committed","Done"} => evidence.target
ArchiveBeforeCommit == evidence.saved => evidence.source /\ evidence.prior /\ evidence.stage /\ evidence.target
ExactCAS == evidence.saved => evidence.cas
ArchiveFromNewHead == evidence.attempted => evidence.saved /\ evidence.checked
KnownPublicationOnly == published => joined /\ evidence.saved /\ evidence.checked /\ evidence.attempted
NoUnknownPublish == evidence.unknown => ~published
ReadyAfterReconcile == ready => published /\ evidence.reconciled
====
