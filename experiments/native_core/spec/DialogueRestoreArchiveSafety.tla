---- MODULE DialogueRestoreArchiveSafety ----
EXTENDS DialoguePhase, Naturals
\* current denotes a joined authenticated native cursor, not a legacy
\* synthesized cut. Actual storage authentication remains a producer guard.
\* modulesPrepared signifies complete domain preparation, not opaque shell validity.
VARIABLES next,pending,ready,claimed,priorPending,observed,current,reconciled,modulesPrepared,last
vars == <<state,event,next,pending,ready,claimed,priorPending,observed,current,reconciled,modulesPrepared,last>>
Limit == 3
SafetyInit ==
  /\ Init /\ next=1 /\ pending=0 /\ ready=FALSE /\ claimed=0 /\ priorPending=0
  /\ observed=FALSE /\ current=FALSE /\ reconciled=FALSE /\ modulesPrepared=FALSE /\ last="init"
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
  /\ UNCHANGED <<observed,current,reconciled,modulesPrepared>>
Complete ==
  /\ pending#0 /\ ~ready /\ ready'=TRUE /\ last'="complete"
  /\ UNCHANGED <<state,event,next,pending,claimed,observed,current,reconciled,modulesPrepared>>
TakeRestore ==
  /\ state="Restoring" /\ Claim /\ observed'=TRUE /\ current' \in BOOLEAN /\ modulesPrepared' \in BOOLEAN
  /\ last'="take" /\ UNCHANGED <<state,event,reconciled>>
DirectReady ==
  /\ state="Restoring" /\ pending=0 /\ observed /\ ~current /\ modulesPrepared
  /\ Next /\ event'="Restored" /\ last'="ready"
  /\ UNCHANGED <<next,pending,ready,claimed,observed,current,reconciled,modulesPrepared>>
Reconcile ==
  /\ modulesPrepared /\ observed /\ current /\ Arm("ReconcileRestored") /\ last'="reconcile"
  /\ UNCHANGED <<observed,current,reconciled,modulesPrepared>>
TakeReconcile ==
  /\ state="RestoreReconciling" /\ Claim /\ reconciled' \in BOOLEAN
  /\ last'="take" /\ UNCHANGED <<state,event,observed,current,modulesPrepared>>
ReadyRecovered ==
  /\ state="RestoreReconciling" /\ pending=0 /\ reconciled
  /\ Next /\ event'="Restored" /\ last'="ready"
  /\ UNCHANGED <<next,pending,ready,claimed,observed,current,reconciled,modulesPrepared>>
End ==
  /\ pending=0 /\ Next /\ event' \in {"Fault","Close"} /\ last'="end"
  /\ UNCHANGED <<next,pending,ready,claimed,observed,current,reconciled,modulesPrepared>>
SafetyNext ==
  /\ (Restore \/ Complete \/ TakeRestore \/ DirectReady \/ Reconcile \/ TakeReconcile \/ ReadyRecovered \/ End)
  /\ priorPending'=pending
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
ExactJoin == last="take" => claimed=priorPending
ArchiveFromCurrent == state="RestoreReconciling" => current /\ observed /\ modulesPrepared
ReadyAfterRecovery == state="Ready" => observed /\ modulesPrepared /\ (~current \/ reconciled)
SingleCredit == (ready => pending#0) /\ (state \in {"Ready","Closed","Faulted"} => pending=0)
====
