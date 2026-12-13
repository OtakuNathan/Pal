\* GENERATED from module_background_phase.inc -- DO NOT EDIT
\* Extend ModuleBackgroundPhase in a separate module for business properties.
---- MODULE ModuleBackgroundPhase ----

VARIABLES state, event

States == {"Open", "Retired"}
Events == {"Acquire", "Close", "Retire", "Resume", "Inspect"}
AllowedTerminals == {}

Init == state = "Open" /\ event = "NONE"

Next ==
  \/ /\ state = "Open" /\ state' = "Open" /\ event' = "Acquire"
  \/ /\ state = "Open" /\ state' = "Open" /\ event' = "Close"
  \/ /\ state = "Open" /\ state' = "Retired" /\ event' = "Retire"
  \/ /\ state = "Open" /\ state' = "Open" /\ event' = "Resume"
  \/ /\ state = "Open" /\ state' = "Open" /\ event' = "Inspect"
  \/ /\ state = "Retired" /\ state' = "Retired" /\ event' = "Close"
  \/ /\ state = "Retired" /\ state' = "Retired" /\ event' = "Retire"
  \/ /\ state = "Retired" /\ state' = "Open" /\ event' = "Resume"
  \/ /\ state = "Retired" /\ state' = "Retired" /\ event' = "Inspect"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
