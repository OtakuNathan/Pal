\* GENERATED from file_execution_owner_phase.inc -- DO NOT EDIT
\* Extend FileExecutionOwnerPhase in a separate module for business properties.
---- MODULE FileExecutionOwnerPhase ----

VARIABLES state, event

States == {"Open", "Draining", "Stopping", "Closed"}
Events == {"Close", "Stop", "Join"}
AllowedTerminals == {"Closed"}

Init == state = "Open" /\ event = "NONE"

Next ==
  \/ /\ state = "Open" /\ state' = "Draining" /\ event' = "Close"
  \/ /\ state = "Draining" /\ state' = "Closed" /\ event' = "Join"
  \/ /\ state = "Open" /\ state' = "Stopping" /\ event' = "Stop"
  \/ /\ state = "Draining" /\ state' = "Stopping" /\ event' = "Stop"
  \/ /\ state = "Stopping" /\ state' = "Closed" /\ event' = "Join"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
