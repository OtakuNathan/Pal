---- MODULE ActiveTailCompactSafety ----
EXTENDS Naturals
\* Abstract only the active-right token and durable archive debt guards.
\* The existing Jacquard compact/cut/journal machines retain their topology.
VARIABLES right, captured, staged, atStage, installed, atInstall,
          durable, reconciled, advanced, closed, pending, consumed, kept
vars == <<closed,pending,consumed,kept,right,captured,staged,atStage,installed,atInstall,durable,reconciled,advanced>>
Init ==
  /\ closed \in 0..2 /\ pending \in 0..2
  /\ consumed=0 /\ kept=closed+pending
  /\ right=1 /\ captured=0 /\ staged=0 /\ atStage=0
  /\ installed=FALSE /\ atInstall=0
  /\ durable=FALSE /\ reconciled=FALSE /\ advanced=FALSE
Capture ==
  /\ ~installed /\ captured'=right
  /\ UNCHANGED <<closed,pending,consumed,kept,right,staged,atStage,installed,atInstall,durable,reconciled,advanced>>
Drift ==
  /\ ~installed /\ right<3 /\ right'=right+1
  /\ UNCHANGED <<closed,pending,consumed,kept,captured,staged,atStage,installed,atInstall,durable,reconciled,advanced>>
Stage ==
  /\ ~installed /\ captured#0 /\ captured=right
  /\ staged'=captured /\ atStage'=right
  /\ UNCHANGED <<closed,pending,consumed,kept,right,captured,installed,atInstall,durable,reconciled,advanced>>
Install ==
  /\ ~installed /\ staged#0 /\ captured=staged /\ staged=right
  /\ installed'=TRUE /\ atInstall'=right
  /\ consumed'=closed /\ kept'=pending
  /\ right'=IF closed>0 THEN right+1 ELSE right
  /\ UNCHANGED <<closed,pending,captured,staged,atStage,durable,reconciled,advanced>>
Save ==
  /\ installed /\ ~durable /\ durable'=TRUE
  /\ UNCHANGED <<closed,pending,consumed,kept,right,captured,staged,atStage,installed,atInstall,reconciled,advanced>>
Reconcile ==
  /\ installed /\ durable /\ ~reconciled /\ reconciled'=TRUE
  /\ UNCHANGED <<closed,pending,consumed,kept,right,captured,staged,atStage,installed,atInstall,durable,advanced>>
Advance ==
  /\ installed /\ reconciled /\ ~advanced /\ advanced'=TRUE
  /\ UNCHANGED <<closed,pending,consumed,kept,right,captured,staged,atStage,installed,atInstall,durable,reconciled>>
Next == Capture \/ Drift \/ Stage \/ Install \/ Save \/ Reconcile \/ Advance
Spec == Init /\ [][Next]_vars
StagedExact == staged=atStage
ExactInstall == installed => staged=atInstall /\ captured=atInstall
RightRetained == installed => right=(IF closed>0 THEN atInstall+1 ELSE atInstall) /\ right#0
FenceExact == installed => consumed=closed /\ kept=pending
UntouchedBeforeInstall == ~installed => consumed=0 /\ kept=closed+pending
ReconciledDurable == reconciled => installed /\ durable
AdvanceAfterReconcile == advanced => reconciled /\ durable
====
