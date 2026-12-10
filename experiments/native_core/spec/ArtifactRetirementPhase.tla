\* GENERATED from retirement_phase.inc -- DO NOT EDIT
\* Extend ArtifactRetirementPhase in a separate module for business properties.
---- MODULE ArtifactRetirementPhase ----

VARIABLES state, event

States == {"Start", "Pending", "Failed", "Done"}
Events == {"Publish", "Retain", "Complete"}
AllowedTerminals == {"Failed", "Done"}

Init == state = "Start" /\ event = "NONE"

Next ==
  \/ /\ state = "Start" /\ state' = "Pending" /\ event' = "Publish"
  \/ /\ state = "Pending" /\ state' = "Failed" /\ event' = "Retain"
  \/ /\ state = "Pending" /\ state' = "Done" /\ event' = "Complete"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
