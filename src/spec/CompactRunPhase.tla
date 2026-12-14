\* GENERATED from compact_run_phase.inc -- DO NOT EDIT
\* Extend CompactRunPhase in a separate module for business properties.
---- MODULE CompactRunPhase ----

VARIABLES state, event

States == {"Running", "Ready", "Committed", "Cancelled", "Failed"}
Events == {"MarkReady", "Commit", "Cancel", "Fail"}
AllowedTerminals == {"Committed", "Cancelled", "Failed"}

Init == state = "Running" /\ event = "NONE"

Next ==
  \/ /\ state = "Running" /\ state' = "Ready" /\ event' = "MarkReady"
  \/ /\ state = "Running" /\ state' = "Cancelled" /\ event' = "Cancel"
  \/ /\ state = "Running" /\ state' = "Failed" /\ event' = "Fail"
  \/ /\ state = "Ready" /\ state' = "Committed" /\ event' = "Commit"
  \/ /\ state = "Ready" /\ state' = "Cancelled" /\ event' = "Cancel"
  \/ /\ state = "Ready" /\ state' = "Failed" /\ event' = "Fail"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
