\* GENERATED from api_key_binding_phase.inc -- DO NOT EDIT
\* Extend ApiKeyBindingPhase in a separate module for business properties.
---- MODULE ApiKeyBindingPhase ----

VARIABLES state, event

States == {"Idle", "Resolving", "Bound", "Refused"}
Events == {"Resolve", "ResolveFailed", "Publish", "Refuse"}
AllowedTerminals == {"Bound", "Refused"}

Init == state = "Idle" /\ event = "NONE"

Next ==
  \/ /\ state = "Idle" /\ state' = "Resolving" /\ event' = "Resolve"
  \/ /\ state = "Resolving" /\ state' = "Idle" /\ event' = "ResolveFailed"
  \/ /\ state = "Resolving" /\ state' = "Bound" /\ event' = "Publish"
  \/ /\ state = "Resolving" /\ state' = "Refused" /\ event' = "Refuse"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
