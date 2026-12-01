---- MODULE WebSocketBridgePhaseSafety ----
EXTENDS WebSocketBridgePhase, Naturals
VARIABLES wake, anchor, accepting, closed
vars == <<state,event,wake,anchor,accepting,closed>>
SafetyInit == Init /\ wake = FALSE /\ anchor = FALSE /\ accepting = FALSE /\ closed = 0
Attach ==
  /\ Next /\ event' = "Attach"
  /\ wake' = TRUE /\ anchor' = TRUE /\ accepting' = TRUE
  /\ UNCHANGED closed
Refuse ==
  /\ Next /\ event' = "Refuse"
  /\ UNCHANGED <<wake,anchor,accepting,closed>>
Stop ==
  /\ Next /\ event' = "Stop"
  /\ accepting' = FALSE
  /\ UNCHANGED <<wake,anchor,closed>>
Closed ==
  /\ Next /\ event' = "Closed"
  /\ wake' = FALSE /\ anchor' = FALSE /\ closed' = closed + 1
  /\ UNCHANGED accepting
SafetySpec == SafetyInit /\ [][Attach \/ Refuse \/ Stop \/ Closed]_vars
AdmissionCoherence == accepting = (state = "Open")
WakeCoherence == /\ wake = (state \in {"Open","Closing"}) /\ anchor = wake
OnePhysicalJoin == closed \in 0..1
====
