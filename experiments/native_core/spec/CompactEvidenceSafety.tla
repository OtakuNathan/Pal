---- MODULE CompactEvidenceSafety ----
EXTENDS CompactAdmissionPhase, Naturals
VARIABLES sourceReady, pendingNeeded, pendingReady, markerReady, proposalReady, replayExact, counted, published
vars == <<state,event,sourceReady,pendingNeeded,pendingReady,markerReady,proposalReady,replayExact,counted,published>>
None == 3

EvidenceInit ==
  /\ Init /\ sourceReady=FALSE /\ pendingNeeded=FALSE /\ pendingReady=FALSE
  /\ markerReady=FALSE /\ proposalReady=FALSE /\ replayExact=FALSE
  /\ counted=None /\ published=None
Advance ==
  /\ Next
  /\ (event'="Authorize" => sourceReady /\ (~pendingNeeded \/ pendingReady))
  /\ (event'="Submitted" => markerReady)
  /\ (event'="CheckSuccessor" => proposalReady /\ replayExact)
  /\ (event'="Accept" => counted#None)
  /\ pendingNeeded'=(pendingNeeded \/ event'="PreparePending")
  /\ markerReady'=(markerReady \/ event'="Authorize")
  /\ proposalReady'=(proposalReady \/ event'="Submitted")
  /\ IF event'="CheckSuccessor" THEN counted' \in 0..2 ELSE counted'=counted
  /\ published'=IF event'="Accept" THEN counted ELSE published
  /\ UNCHANGED <<sourceReady,pendingReady,replayExact>>
ReadSource ==
  /\ state="Describe" /\ ~sourceReady
  /\ sourceReady'=TRUE /\ UNCHANGED <<state,event,pendingNeeded,pendingReady,markerReady,proposalReady,replayExact,counted,published>>
ReadPending ==
  /\ state="Describe" /\ sourceReady /\ pendingNeeded /\ ~pendingReady
  /\ pendingReady'=TRUE /\ UNCHANGED <<state,event,pendingNeeded,sourceReady,markerReady,proposalReady,replayExact,counted,published>>
MatchReplay ==
  /\ state="Successor" /\ proposalReady /\ ~replayExact
  /\ replayExact'=TRUE /\ UNCHANGED <<state,event,sourceReady,pendingNeeded,pendingReady,markerReady,proposalReady,counted,published>>
EvidenceSpec == EvidenceInit /\ [][Advance \/ ReadSource \/ ReadPending \/ MatchReplay]_vars
EvidenceOrdered == state \in {"Submit","Successor","Binding","Complete"} => sourceReady /\ (~pendingNeeded \/ pendingReady)
PendingOrdered == pendingReady => sourceReady /\ pendingNeeded
MarkerReady == state \in {"Submit","Successor","Binding","Complete"} => markerReady
ProposalJoined == state \in {"Successor","Binding","Complete"} => markerReady /\ proposalReady
CountExact == state \in {"Binding","Complete"} => replayExact /\ proposalReady /\ counted \in 0..2
PublicationExact == IF state="Complete" THEN published=counted /\ published \in 0..2 ELSE published=None
====
