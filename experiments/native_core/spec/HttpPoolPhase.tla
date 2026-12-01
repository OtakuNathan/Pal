\* GENERATED from http_pool_phase.inc -- DO NOT EDIT
\* Extend HttpPoolPhase in a separate module for business properties.
---- MODULE HttpPoolPhase ----

VARIABLES state, event

States == {"Creating", "Open", "Retired", "Stopping", "Closing", "Closed"}
Events == {"Ready", "Retire", "Stop", "CloseHandles", "Joined"}
AllowedTerminals == {"Closed"}

Init == state = "Creating" /\ event = "NONE"

Next ==
  \/ /\ state = "Creating" /\ state' = "Open" /\ event' = "Ready"
  \/ /\ state = "Creating" /\ state' = "Closing" /\ event' = "CloseHandles"
  \/ /\ state = "Open" /\ state' = "Retired" /\ event' = "Retire"
  \/ /\ state = "Open" /\ state' = "Stopping" /\ event' = "Stop"
  \/ /\ state = "Retired" /\ state' = "Stopping" /\ event' = "Stop"
  \/ /\ state = "Retired" /\ state' = "Closing" /\ event' = "CloseHandles"
  \/ /\ state = "Stopping" /\ state' = "Closing" /\ event' = "CloseHandles"
  \/ /\ state = "Closing" /\ state' = "Closed" /\ event' = "Joined"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
