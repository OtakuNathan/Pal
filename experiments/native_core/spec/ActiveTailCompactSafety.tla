---- MODULE ActiveTailCompactSafety ----
EXTENDS Naturals
\* Abstract only the active-right token and durable archive debt guards.
\* The existing Jacquard compact/cut/journal machines retain their topology.
VARIABLES right, captured, staged, atStage, installed, atInstall,
          durable, reconciled, advanced
vars == <<right,captured,staged,atStage,installed,atInstall,durable,reconciled,advanced>>
Init ==
  /\ right=1 /\ captured=0 /\ staged=0 /\ atStage=0
  /\ installed=FALSE /\ atInstall=0
  /\ durable=FALSE /\ reconciled=FALSE /\ advanced=FALSE
Capture ==
  /\ ~installed /\ captured'=right
  /\ UNCHANGED <<right,staged,atStage,installed,atInstall,durable,reconciled,advanced>>
Drift ==
  /\ ~installed /\ right<3 /\ right'=right+1
  /\ UNCHANGED <<captured,staged,atStage,installed,atInstall,durable,reconciled,advanced>>
Stage ==
  /\ ~installed /\ captured#0 /\ captured=right
  /\ staged'=captured /\ atStage'=right
  /\ UNCHANGED <<right,captured,installed,atInstall,durable,reconciled,advanced>>
Install ==
  /\ ~installed /\ staged#0 /\ captured=staged /\ staged=right
  /\ installed'=TRUE /\ atInstall'=right /\ right'=right
  /\ UNCHANGED <<captured,staged,atStage,durable,reconciled,advanced>>
Save ==
  /\ installed /\ ~durable /\ durable'=TRUE
  /\ UNCHANGED <<right,captured,staged,atStage,installed,atInstall,reconciled,advanced>>
Reconcile ==
  /\ installed /\ durable /\ ~reconciled /\ reconciled'=TRUE
  /\ UNCHANGED <<right,captured,staged,atStage,installed,atInstall,durable,advanced>>
Advance ==
  /\ installed /\ reconciled /\ ~advanced /\ advanced'=TRUE
  /\ UNCHANGED <<right,captured,staged,atStage,installed,atInstall,durable,reconciled>>
Next == Capture \/ Drift \/ Stage \/ Install \/ Save \/ Reconcile \/ Advance
Spec == Init /\ [][Next]_vars
StagedExact == staged=atStage
ExactInstall == installed => staged=atInstall /\ captured=atInstall
RightRetained == installed => right=atInstall /\ right#0
ReconciledDurable == reconciled => installed /\ durable
AdvanceAfterReconcile == advanced => reconciled /\ durable
====
