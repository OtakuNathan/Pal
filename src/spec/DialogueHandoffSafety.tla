---- MODULE DialogueHandoffSafety ----
EXTENDS DialoguePhase, Naturals
\* Compose the existing compact receipt obligations with explicit human
\* consent, source CAS observation and fresh target advice. The compact
\* and model-host specifications own the detailed physical ticket joins.
VARIABLES permit, claimed, accepted, sourceCurrent, joined, installed,
          durable, reconciled, targetCurrent, fits, selected, last
vars == <<state,event,permit,claimed,accepted,sourceCurrent,joined,installed,
          durable,reconciled,targetCurrent,fits,selected,last>>
SafetyInit ==
  /\ Init /\ permit=0 /\ claimed=0 /\ accepted=FALSE /\ sourceCurrent=FALSE
  /\ joined=FALSE /\ installed=FALSE /\ durable=FALSE /\ reconciled=FALSE
  /\ targetCurrent=FALSE /\ fits=FALSE /\ selected=FALSE /\ last="init"
Proofs == UNCHANGED <<sourceCurrent,joined,installed,durable,reconciled,targetCurrent,fits,selected>>
Boot ==
  /\ Next /\ event' \in {"Restore","Restored"} /\ last'="boot"
  /\ UNCHANGED <<permit,claimed,accepted>> /\ Proofs
Advice ==
  /\ ~accepted /\ Next /\ event'="Control" /\ last'="advice"
  /\ permit'=0 /\ UNCHANGED <<claimed,accepted>> /\ Proofs
TakeAdvice ==
  /\ state="Controlling" /\ Next /\ event'="Finish" /\ last'="permit"
  /\ permit' \in 1..2 /\ UNCHANGED <<claimed,accepted>> /\ Proofs
Confirm ==
  /\ permit#0 /\ ~accepted
  /\ \E token \in 1..2:
       /\ token=permit /\ claimed'=token
  /\ Next /\ event'="CheckHandoff" /\ accepted'=TRUE /\ last'="confirmed"
  /\ UNCHANGED permit /\ Proofs
Bind ==
  /\ state="HandoffChecking" /\ Next /\ event'="BindCompact"
  /\ sourceCurrent /\ last'="bound"
  /\ UNCHANGED <<permit,claimed,accepted>> /\ Proofs
CheckSource ==
  /\ state="HandoffChecking" /\ ~sourceCurrent /\ sourceCurrent' \in BOOLEAN
  /\ UNCHANGED <<state,event,permit,claimed,accepted,joined,installed,durable,reconciled,targetCurrent,fits,selected>>
  /\ last'="source"
Steps ==
  /\ accepted /\ Next /\ event' \in {"MeasureCompact","OpenCompact","ObserveCompact","JoinCompact"}
  /\ last'="compact" /\ UNCHANGED <<permit,claimed,accepted>> /\ Proofs
Join ==
  /\ state="CompactJoining" /\ ~joined /\ joined' \in BOOLEAN
  /\ UNCHANGED <<state,event,permit,claimed,accepted,sourceCurrent,installed,durable,reconciled,targetCurrent,fits,selected>>
  /\ last'="join"
Archive ==
  /\ joined /\ Next /\ event'="ArchiveCompact" /\ last'="archived"
  /\ UNCHANGED <<permit,claimed,accepted>> /\ Proofs
Save ==
  /\ Next /\ event'="SaveCompact" /\ installed'=TRUE /\ last'="installed"
  /\ UNCHANGED <<permit,claimed,accepted,sourceCurrent,joined,durable,reconciled,targetCurrent,fits,selected>>
Saved ==
  /\ state="CompactSaving" /\ installed /\ ~durable /\ durable' \in BOOLEAN
  /\ UNCHANGED <<state,event,permit,claimed,accepted,sourceCurrent,joined,installed,reconciled,targetCurrent,fits,selected>>
  /\ last'="saved"
Reconcile ==
  /\ durable /\ Next /\ event'="ReconcileCompact" /\ last'="reconciling"
  /\ UNCHANGED <<permit,claimed,accepted>> /\ Proofs
Reconciled ==
  /\ state="CompactReconciling" /\ ~reconciled /\ reconciled' \in BOOLEAN
  /\ UNCHANGED <<state,event,permit,claimed,accepted,sourceCurrent,joined,installed,durable,targetCurrent,fits,selected>>
  /\ last'="reconciled"
Reassess ==
  /\ installed /\ durable /\ reconciled
  /\ Next /\ event'="AdviseHandoff" /\ last'="reassess"
  /\ UNCHANGED <<permit,claimed,accepted>> /\ Proofs
Fresh ==
  /\ state="HandoffAdvising" /\ targetCurrent' \in BOOLEAN /\ fits' \in BOOLEAN
  /\ UNCHANGED <<state,event,permit,claimed,accepted,sourceCurrent,joined,installed,durable,reconciled,selected>>
  /\ last'="fresh"
Select ==
  /\ targetCurrent /\ fits
  /\ Next /\ event'="SelectHandoff" /\ last'="select"
  /\ UNCHANGED <<permit,claimed,accepted>> /\ Proofs
Commit ==
  /\ state="HandoffSelecting" /\ Next /\ event'="Finish" /\ selected' \in BOOLEAN
  /\ last'="commit"
  /\ UNCHANGED <<permit,claimed,accepted,sourceCurrent,joined,installed,durable,reconciled,targetCurrent,fits>>
Refuse ==
  /\ accepted /\ Next /\ event' \in {"Finish","Fault"} /\ state# "HandoffSelecting"
  /\ state# "Ready" /\ state# "Controlling" /\ last'="refused"
  /\ UNCHANGED <<permit,claimed,accepted>> /\ Proofs
Close ==
  /\ Next /\ event'="Close" /\ last'="closed"
  /\ UNCHANGED <<permit,claimed,accepted>> /\ Proofs
SafetyNext == Boot \/ Advice \/ TakeAdvice \/ Confirm \/ CheckSource \/ Bind \/ Steps \/
              Join \/ Archive \/ Save \/ Saved \/ Reconcile \/ Reconciled \/ Reassess \/
              Fresh \/ Select \/ Commit \/ Refuse \/ Close
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
ExactConfirmation == accepted => permit#0 /\ claimed=permit
SourceBeforeCompact == state \in {"CompactBinding","CompactPreparing","CompactOpening","CompactObserving","CompactJoining",
    "CompactArchiving","CompactSaving","CompactReconciling","HandoffAdvising","HandoffSelecting"} => accepted /\ sourceCurrent
JoinedBeforeInstall == installed => joined
DurableBeforeAdvice == state \in {"HandoffAdvising","HandoffSelecting"} => installed /\ durable /\ reconciled
FreshBeforeSelect == state="HandoffSelecting" => targetCurrent /\ fits
CommitAfterHandoff == selected => accepted /\ sourceCurrent /\ joined /\ installed /\ durable /\ reconciled /\ targetCurrent /\ fits
====
