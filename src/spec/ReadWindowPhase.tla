\* GENERATED from read_window_phase.inc -- DO NOT EDIT
\* Extend ReadWindowPhase in a separate module for business properties.
---- MODULE ReadWindowPhase ----

VARIABLES state, event

States == {"Collecting", "Draining", "Ready", "Publishing", "Settled", "Discarded"}
Events == {"Receive", "Join", "Stop", "Claim", "Advance", "Finish", "Reject"}
AllowedTerminals == {"Settled", "Discarded"}

Init == state = "Collecting" /\ event = "NONE"

Next ==
  \/ /\ state = "Collecting" /\ state' = "Collecting" /\ event' = "Receive"
  \/ /\ state = "Collecting" /\ state' = "Ready" /\ event' = "Join"
  \/ /\ state = "Collecting" /\ state' = "Draining" /\ event' = "Stop"
  \/ /\ state = "Draining" /\ state' = "Draining" /\ event' = "Receive"
  \/ /\ state = "Draining" /\ state' = "Discarded" /\ event' = "Join"
  \/ /\ state = "Ready" /\ state' = "Publishing" /\ event' = "Claim"
  \/ /\ state = "Publishing" /\ state' = "Ready" /\ event' = "Advance"
  \/ /\ state = "Publishing" /\ state' = "Settled" /\ event' = "Finish"
  \/ /\ state = "Publishing" /\ state' = "Discarded" /\ event' = "Reject"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
