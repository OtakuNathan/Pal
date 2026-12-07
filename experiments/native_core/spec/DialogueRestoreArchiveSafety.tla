---- MODULE DialogueRestoreArchiveSafety ----
EXTENDS DialoguePhase, Naturals
\* current denotes a joined authenticated native cursor, not a legacy
\* synthesized cut. Actual storage authentication remains a producer guard.
VARIABLES next,pending,ready,claimed,priorPending,observed,current,reconciled,last
vars == <<state,event,next,pending,ready,claimed,priorPending,observed,current,reconciled,last>>
Limit == 3
SafetyInit ==
  /\ Init /\ next=1 /\ pending=0 /\ ready=FALSE /\ claimed=0 /\ priorPending=0
  /\ observed=FALSE /\ current=FALSE /\ reconciled=FALSE /\ last="init"
Arm(ev) ==
  /\ pending=0 /\ next<=Limit /\ Next /\ event'=ev
  /\ pending'=next /\ next'=next+1 /\ ready'=FALSE /\ UNCHANGED claimed
Claim ==
  /\ pending#0 /\ ready
  /\ \E ticket \in 1..Limit:
       /\ ticket=pending /\ claimed'=ticket
  /\ pending'=0 /\ ready'=FALSE /\ UNCHANGED next
Restore ==
  /\ Arm("Restore") /\ last'="restore"
  /\ UNCHANGED <<observed,current,reconciled>>
Complete ==
  /\ pending#0 /\ ~ready /\ ready'=TRUE /\ last'="complete"
  /\ UNCHANGED <<state,event,next,pending,claimed,observed,current,reconciled>>
TakeRestore ==
  /\ state="Restoring" /\ Claim /\ observed'=TRUE /\ current' \in BOOLEAN
  /\ last'="take" /\ UNCHANGED <<state,event,reconciled>>
DirectReady ==
  /\ state="Restoring" /\ pending=0 /\ observed /\ ~current
  /\ Next /\ event'="Restored" /\ last'="ready"
  /\ UNCHANGED <<next,pending,ready,claimed,observed,current,reconciled>>
Reconcile ==
  /\ observed /\ current /\ Arm("ReconcileRestored") /\ last'="reconcile"
  /\ UNCHANGED <<observed,current,reconciled>>
TakeReconcile ==
  /\ state="RestoreReconciling" /\ Claim /\ reconciled' \in BOOLEAN
  /\ last'="take" /\ UNCHANGED <<state,event,observed,current>>
ReadyRecovered ==
  /\ state="RestoreReconciling" /\ pending=0 /\ reconciled
  /\ Next /\ event'="Restored" /\ last'="ready"
  /\ UNCHANGED <<next,pending,ready,claimed,observed,current,reconciled>>
End ==
  /\ pending=0 /\ Next /\ event' \in {"Fault","Close"} /\ last'="end"
  /\ UNCHANGED <<next,pending,ready,claimed,observed,current,reconciled>>
SafetyNext ==
  /\ (Restore \/ Complete \/ TakeRestore \/ DirectReady \/ Reconcile \/ TakeReconcile \/ ReadyRecovered \/ End)
  /\ priorPending'=pending
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
ExactJoin == last="take" => claimed=priorPending
ArchiveFromCurrent == state="RestoreReconciling" => current /\ observed
ReadyAfterRecovery == state="Ready" => observed /\ (~current \/ reconciled)
SingleCredit == (ready => pending#0) /\ (state \in {"Ready","Closed","Faulted"} => pending=0)
====
