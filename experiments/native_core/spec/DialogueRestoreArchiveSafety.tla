---- MODULE DialogueRestoreArchiveSafety ----
EXTENDS DialoguePhase, Naturals
\* Current denotes an authenticated native cursor, not a synthesized cut.
\* Active denotes a restored unfinished turn; its repaired graph is
\* inaccessible until the repair checkpoint AND archive effect have joined.
VARIABLES next,pending,ready,claimed,priorPending,observed,current,reconciled,modulesPrepared,active,repaired,saved,last
vars == <<state,event,next,pending,ready,claimed,priorPending,observed,current,reconciled,modulesPrepared,active,repaired,saved,last>>
Limit == 4
SafetyInit ==
  /\ Init /\ next=1 /\ pending=0 /\ ready=FALSE /\ claimed=0 /\ priorPending=0
  /\ observed=FALSE /\ current=FALSE /\ reconciled=FALSE /\ modulesPrepared=FALSE /\ last="init"
  /\ active=FALSE /\ repaired=FALSE /\ saved=FALSE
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
  /\ UNCHANGED <<observed,current,reconciled,modulesPrepared,active,repaired,saved>>
Complete ==
  /\ pending#0 /\ ~ready /\ ready'=TRUE /\ last'="complete"
  /\ UNCHANGED <<state,event,next,pending,claimed,observed,current,reconciled,modulesPrepared,active,repaired,saved>>
TakeRestore ==
  /\ state="Restoring" /\ Claim /\ observed'=TRUE /\ current' \in BOOLEAN /\ modulesPrepared' \in BOOLEAN
  /\ active' \in BOOLEAN
  /\ last'="take" /\ UNCHANGED <<state,event,reconciled,repaired,saved>>
DirectReady ==
  /\ state="Restoring" /\ pending=0 /\ observed /\ ~current /\ modulesPrepared /\ ~active
  /\ Next /\ event'="Restored" /\ last'="ready"
  /\ UNCHANGED <<next,pending,ready,claimed,observed,current,reconciled,modulesPrepared,active,repaired,saved>>
Recover ==
  /\ modulesPrepared /\ observed /\ active /\ Arm("RecoverActive") /\ last'="recover"
  /\ repaired'=TRUE
  /\ UNCHANGED <<observed,current,reconciled,modulesPrepared,active,saved>>
TakeRecovery ==
  /\ state="RestoreSaving" /\ Claim /\ saved' \in BOOLEAN
  /\ current'=IF saved' THEN TRUE ELSE current
  /\ last'="take" /\ UNCHANGED <<state,event,observed,reconciled,modulesPrepared,active,repaired>>
Reconcile ==
  /\ modulesPrepared /\ observed /\ current /\ Arm("ReconcileRestored") /\ last'="reconcile"
  /\ (~active \/ saved)
  /\ UNCHANGED <<observed,current,reconciled,modulesPrepared,active,repaired,saved>>
TakeReconcile ==
  /\ state="RestoreReconciling" /\ Claim /\ reconciled' \in BOOLEAN
  /\ last'="take" /\ UNCHANGED <<state,event,observed,current,modulesPrepared,active,repaired,saved>>
ReadyRecovered ==
  /\ state="RestoreReconciling" /\ pending=0 /\ reconciled
  /\ Next /\ event'="Restored" /\ last'="ready"
  /\ UNCHANGED <<next,pending,ready,claimed,observed,current,reconciled,modulesPrepared,active,repaired,saved>>
End ==
  /\ pending=0 /\ Next /\ event' \in {"Fault","Close"} /\ last'="end"
  /\ UNCHANGED <<next,pending,ready,claimed,observed,current,reconciled,modulesPrepared,active,repaired,saved>>
SafetyNext ==
  /\ (Restore \/ Complete \/ TakeRestore \/ DirectReady \/ Recover \/ TakeRecovery \/ Reconcile \/ TakeReconcile \/ ReadyRecovered \/ End)
  /\ priorPending'=pending
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
ExactJoin == last="take" => claimed=priorPending
ArchiveFromCurrent == state="RestoreReconciling" => current /\ observed /\ modulesPrepared
ReadyAfterRecovery == state="Ready" => observed /\ modulesPrepared /\ (~current \/ reconciled)
RecoveryBeforeArchive == state="RestoreReconciling" /\ active => repaired /\ saved
RecoveryBeforeReady == state="Ready" /\ active => repaired /\ saved /\ reconciled
SingleCredit == (ready => pending#0) /\ (state \in {"Ready","Closed","Faulted"} => pending=0)
====
