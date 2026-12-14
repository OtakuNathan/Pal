\* GENERATED from file_registry_phase.inc -- DO NOT EDIT
\* Extend FileRegistryPhase in a separate module for business properties.
---- MODULE FileRegistryPhase ----

VARIABLES state, event

States == {"Ready", "Running", "Closed"}
Events == {"Start", "Finish", "Seal"}
AllowedTerminals == {"Closed"}

Init == state = "Ready" /\ event = "NONE"

Next ==
  \/ /\ state = "Ready" /\ state' = "Running" /\ event' = "Start"
  \/ /\ state = "Running" /\ state' = "Ready" /\ event' = "Finish"
  \/ /\ state = "Ready" /\ state' = "Closed" /\ event' = "Seal"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
