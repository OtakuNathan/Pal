\* GENERATED from dock_hub_phase.inc -- DO NOT EDIT
\* Extend DockHubPhase in a separate module for business properties.
---- MODULE DockHubPhase ----

VARIABLES state, event

States == {"Created", "Running", "Draining", "Closed"}
Events == {"Start", "Shutdown", "Joined"}
AllowedTerminals == {"Closed"}

Init == state = "Created" /\ event = "NONE"

Next ==
  \/ /\ state = "Created" /\ state' = "Running" /\ event' = "Start"
  \/ /\ state = "Created" /\ state' = "Draining" /\ event' = "Shutdown"
  \/ /\ state = "Running" /\ state' = "Draining" /\ event' = "Shutdown"
  \/ /\ state = "Draining" /\ state' = "Closed" /\ event' = "Joined"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
