---- MODULE CompactEvidenceSafety ----
EXTENDS CompactAdmissionPhase, Naturals
VARIABLES sourceReady, pendingNeeded, pendingReady, markerReady, proposalReady, replayExact, baseReady, built, budgeted, counted, published
vars == <<state,event,sourceReady,pendingNeeded,pendingReady,markerReady,proposalReady,replayExact,baseReady,built,budgeted,counted,published>>
None == 3

EvidenceInit ==
  /\ Init /\ sourceReady=FALSE /\ pendingNeeded=FALSE /\ pendingReady=FALSE
  /\ markerReady=FALSE /\ proposalReady=FALSE /\ replayExact=FALSE
  /\ baseReady=FALSE /\ built=FALSE /\ budgeted=FALSE
  /\ counted=None /\ published=None
Advance ==
  /\ Next
  /\ (event'="Authorize" => sourceReady /\ (~pendingNeeded \/ pendingReady))
  /\ (event'="Submitted" => markerReady)
  /\ (event'="CheckSuccessor" => proposalReady /\ replayExact /\ budgeted)
  /\ (event'="Accept" => counted#None)
  /\ pendingNeeded'=(pendingNeeded \/ event'="PreparePending")
  /\ markerReady'=(markerReady \/ event'="Authorize")
  /\ baseReady'=(baseReady \/ event'="Authorize")
  /\ proposalReady'=(proposalReady \/ event'="Submitted")
  /\ IF event'="CheckSuccessor" THEN counted' \in 0..2 ELSE counted'=counted
  /\ published'=IF event'="Accept" THEN counted ELSE published
  /\ UNCHANGED <<sourceReady,pendingReady,replayExact,built,budgeted>>
ReadSource ==
  /\ state="Describe" /\ ~sourceReady
  /\ sourceReady'=TRUE /\ UNCHANGED <<state,event,pendingNeeded,pendingReady,markerReady,proposalReady,replayExact,baseReady,built,budgeted,counted,published>>
ReadPending ==
  /\ state="Describe" /\ sourceReady /\ pendingNeeded /\ ~pendingReady
  /\ pendingReady'=TRUE /\ UNCHANGED <<state,event,pendingNeeded,sourceReady,markerReady,proposalReady,replayExact,baseReady,built,budgeted,counted,published>>
MatchReplay ==
  /\ state="Successor" /\ proposalReady /\ ~replayExact
  /\ replayExact'=TRUE /\ budgeted'=TRUE
  /\ UNCHANGED <<state,event,sourceReady,pendingNeeded,pendingReady,markerReady,proposalReady,baseReady,built,counted,published>>
BuildReplay ==
  /\ state="Successor" /\ proposalReady /\ baseReady /\ ~replayExact
  /\ replayExact'=TRUE /\ built'=TRUE
  /\ UNCHANGED <<state,event,sourceReady,pendingNeeded,pendingReady,markerReady,proposalReady,baseReady,budgeted,counted,published>>
MeasureReplay ==
  /\ state="Successor" /\ built /\ ~budgeted
  /\ budgeted'=TRUE
  /\ UNCHANGED <<state,event,sourceReady,pendingNeeded,pendingReady,markerReady,proposalReady,baseReady,built,replayExact,counted,published>>
EvidenceSpec == EvidenceInit /\ [][Advance \/ ReadSource \/ ReadPending \/ MatchReplay \/ BuildReplay \/ MeasureReplay]_vars
EvidenceOrdered == state \in {"Submit","Successor","Binding","Complete"} => sourceReady /\ (~pendingNeeded \/ pendingReady)
PendingOrdered == pendingReady => sourceReady /\ pendingNeeded
MarkerReady == state \in {"Submit","Successor","Binding","Complete"} => markerReady
ProposalJoined == state \in {"Successor","Binding","Complete"} => markerReady /\ proposalReady
CountExact == state \in {"Binding","Complete"} => replayExact /\ proposalReady /\ budgeted /\ counted \in 0..2
BaseRetained == state \in {"Submit","Successor","Binding","Complete"} => baseReady
BuiltExact == built => baseReady /\ proposalReady /\ replayExact
PublicationExact == IF state="Complete" THEN published=counted /\ published \in 0..2 ELSE published=None
====
