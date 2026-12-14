\* GENERATED from registry_phase.inc -- DO NOT EDIT
\* Extend ModelRegistryPhase in a separate module for business properties.
---- MODULE ModelRegistryPhase ----

VARIABLES state, event

States == {"Open", "Draining", "Closed"}
Events == {"Shutdown", "Joined"}
AllowedTerminals == {"Closed"}

Init == state = "Open" /\ event = "NONE"

Next ==
  \/ /\ state = "Open" /\ state' = "Draining" /\ event' = "Shutdown"
  \/ /\ state = "Draining" /\ state' = "Closed" /\ event' = "Joined"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
