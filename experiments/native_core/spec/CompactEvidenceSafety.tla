---- MODULE CompactEvidenceSafety ----
EXTENDS CompactAdmissionPhase
VARIABLES sourceReady, pendingNeeded, pendingReady
vars == <<state,event,sourceReady,pendingNeeded,pendingReady>>

EvidenceInit ==
  /\ Init /\ sourceReady=FALSE /\ pendingNeeded=FALSE /\ pendingReady=FALSE
Advance ==
  /\ Next
  /\ (event'="Authorize" => sourceReady /\ (~pendingNeeded \/ pendingReady))
  /\ pendingNeeded'=(pendingNeeded \/ event'="PreparePending")
  /\ UNCHANGED <<sourceReady,pendingReady>>
ReadSource ==
  /\ state="Describe" /\ ~sourceReady
  /\ sourceReady'=TRUE /\ UNCHANGED <<state,event,pendingNeeded,pendingReady>>
ReadPending ==
  /\ state="Describe" /\ sourceReady /\ pendingNeeded /\ ~pendingReady
  /\ pendingReady'=TRUE /\ UNCHANGED <<state,event,pendingNeeded,sourceReady>>
EvidenceSpec == EvidenceInit /\ [][Advance \/ ReadSource \/ ReadPending]_vars
EvidenceOrdered == state \in {"Submit","Successor","Binding","Complete"} => sourceReady /\ (~pendingNeeded \/ pendingReady)
PendingOrdered == pendingReady => sourceReady /\ pendingNeeded
====
