\* GENERATED from module_lifecycle_phase.inc -- DO NOT EDIT
\* Extend ModuleLifecyclePhase in a separate module for business properties.
---- MODULE ModuleLifecyclePhase ----

VARIABLES state, event

States == {"Resolving", "Calling", "Done"}
Events == {"Select", "NoOwner", "Settle", "Abandon"}
AllowedTerminals == {"Done"}

Init == state = "Resolving" /\ event = "NONE"

Next ==
  \/ /\ state = "Resolving" /\ state' = "Calling" /\ event' = "Select"
  \/ /\ state = "Resolving" /\ state' = "Done" /\ event' = "NoOwner"
  \/ /\ state = "Resolving" /\ state' = "Done" /\ event' = "Abandon"
  \/ /\ state = "Calling" /\ state' = "Done" /\ event' = "Settle"
  \/ /\ state = "Calling" /\ state' = "Done" /\ event' = "Abandon"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
