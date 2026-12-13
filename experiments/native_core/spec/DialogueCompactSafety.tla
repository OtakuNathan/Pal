---- MODULE DialogueCompactSafety ----
EXTENDS DialoguePhase, Naturals
\* Abstract producer receipts, not a proof of arbitrary payload guards.
VARIABLES next, pending, ready, claimed, priorPending, terminal,
          joined, candidate, staged, modulesPrepared, installed, durable, reconciled, last
vars == <<state,event,next,pending,ready,claimed,priorPending,terminal,
          joined,candidate,staged,modulesPrepared,installed,durable,reconciled,last>>
Limit == 10
SafetyInit ==
  /\ Init /\ next=1 /\ pending=0 /\ ready=FALSE /\ claimed=0 /\ priorPending=0
  /\ terminal=FALSE /\ joined=FALSE /\ candidate=FALSE /\ staged=FALSE
  /\ modulesPrepared=FALSE /\ installed=FALSE /\ durable=FALSE /\ reconciled=FALSE /\ last="init"
Arm(ev) ==
  /\ pending=0 /\ next<=Limit /\ Next /\ event'=ev
  /\ pending'=next /\ next'=next+1 /\ ready'=FALSE /\ UNCHANGED claimed
Claim ==
  /\ pending#0 /\ ready
  /\ \E ticket \in 1..Limit:
       /\ ticket=pending /\ claimed'=ticket
  /\ pending'=0 /\ ready'=FALSE /\ UNCHANGED next
Keep == UNCHANGED <<terminal,joined,candidate,staged,modulesPrepared,installed,durable,reconciled>>
Boot ==
  /\ Next /\ event' \in {"Restore","Restored"} /\ last'="boot"
  /\ UNCHANGED <<next,pending,ready,claimed>> /\ Keep
Bind ==
  /\ Arm("BindCompact") /\ last'="bind"
  /\ terminal'=FALSE /\ joined'=FALSE /\ candidate'=FALSE /\ staged'=FALSE
  /\ modulesPrepared'=FALSE /\ installed'=FALSE /\ durable'=FALSE /\ reconciled'=FALSE
Measure ==
  /\ Arm("MeasureCompact") /\ last'="measure" /\ Keep
Open ==
  /\ Arm("OpenCompact") /\ last'="open" /\ Keep
Observe ==
  /\ ~terminal /\ Arm("ObserveCompact") /\ last'="observe" /\ Keep
Join ==
  /\ Arm("JoinCompact") /\ last'="join" /\ Keep
Archive ==
  /\ joined /\ terminal /\ candidate
  /\ Arm("ArchiveCompact") /\ last'="archive" /\ Keep
PrepareModules ==
  /\ state="CompactArchiving" /\ pending=0 /\ ~modulesPrepared
  /\ modulesPrepared'=TRUE /\ last'="modules"
  /\ UNCHANGED <<state,event,next,pending,ready,claimed,terminal,joined,candidate,staged,installed,durable,reconciled>>
Save ==
  /\ staged /\ candidate /\ joined /\ modulesPrepared
  /\ Arm("SaveCompact") /\ installed'=TRUE /\ last'="save"
  /\ UNCHANGED <<terminal,joined,candidate,staged,durable,reconciled,modulesPrepared>>
Reconcile ==
  /\ installed /\ durable
  /\ Arm("ReconcileCompact") /\ last'="reconcile" /\ Keep
Complete ==
  /\ pending#0 /\ ~ready /\ ready'=TRUE /\ last'="complete"
  /\ UNCHANGED <<state,event,next,pending,claimed>> /\ Keep
TakeEarly ==
  /\ state \in {"CompactBinding","CompactPreparing","CompactOpening"}
  /\ Claim /\ last'="take"
  /\ UNCHANGED <<state,event>> /\ Keep
TakeObserve ==
  /\ state="CompactObserving" /\ Claim /\ last'="take"
  /\ terminal' \in BOOLEAN
  /\ UNCHANGED <<state,event,joined,candidate,staged,installed,durable,reconciled,modulesPrepared>>
TakeJoin ==
  /\ state="CompactJoining" /\ Claim /\ last'="take"
  /\ joined' \in BOOLEAN
  /\ candidate' \in BOOLEAN /\ (candidate' => terminal /\ joined')
  /\ UNCHANGED <<state,event,terminal,staged,installed,durable,reconciled,modulesPrepared>>
TakeStage ==
  /\ state="CompactArchiving" /\ Claim /\ last'="take"
  /\ staged' \in BOOLEAN
  /\ UNCHANGED <<state,event,terminal,joined,candidate,installed,durable,reconciled,modulesPrepared>>
TakeSave ==
  /\ state="CompactSaving" /\ Claim /\ last'="take"
  /\ durable' \in BOOLEAN
  /\ UNCHANGED <<state,event,terminal,joined,candidate,staged,installed,reconciled,modulesPrepared>>
TakeReconcile ==
  /\ state="CompactReconciling" /\ Claim /\ last'="take"
  /\ reconciled' \in BOOLEAN
  /\ UNCHANGED <<state,event,terminal,joined,candidate,staged,installed,durable,modulesPrepared>>
Finish ==
  /\ pending=0 /\ Next /\ event'="Finish"
  /\ (state="CompactReconciling" => reconciled)
  /\ (state="CompactJoining" => joined)
  /\ last'="finish" /\ UNCHANGED <<next,pending,ready,claimed>> /\ Keep
Fault ==
  /\ pending=0 /\ Next /\ event'="Fault"
  /\ last'="fault" /\ UNCHANGED <<next,pending,ready,claimed>> /\ Keep
Close ==
  /\ pending=0 /\ Next /\ event'="Close"
  /\ last'="close" /\ UNCHANGED <<next,pending,ready,claimed>> /\ Keep
SafetyNext ==
  /\ (Boot \/ Bind \/ Measure \/ Open \/ Observe \/ Join \/ Archive \/ PrepareModules \/ Save \/ Reconcile \/ Complete \/ TakeEarly
       \/ TakeObserve \/ TakeJoin \/ TakeStage \/ TakeSave \/ TakeReconcile \/ Finish \/ Fault \/ Close)
  /\ priorPending'=pending
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
ExactJoin == last="take" => claimed=priorPending
ArchiveAfterJoin == state="CompactArchiving" => terminal /\ joined /\ candidate
InstallAfterStage == installed => staged /\ candidate /\ joined
InstallAfterModules == installed => modulesPrepared
ReconcileAfterSave == state="CompactReconciling" \/ reconciled => installed /\ durable
NoPrematureReady == (state="Ready" /\ installed) => durable /\ reconciled
SingleCredit == (ready => pending#0) /\ (state \in {"Ready","Closed","Faulted"} => pending=0)
====
