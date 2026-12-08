\* GENERATED from generation_fence_phase.inc -- DO NOT EDIT
\* Extend GenerationFencePhase in a separate module for business properties.
---- MODULE GenerationFencePhase ----

VARIABLES state, event

States == {"Idle", "Held", "Released", "Abandoned"}
Events == {"Acquire", "Release", "Abandon"}
AllowedTerminals == {"Released", "Abandoned"}

Init == state = "Idle" /\ event = "NONE"

Next ==
  \/ /\ state = "Idle" /\ state' = "Held" /\ event' = "Acquire"
  \/ /\ state = "Idle" /\ state' = "Abandoned" /\ event' = "Abandon"
  \/ /\ state = "Held" /\ state' = "Released" /\ event' = "Release"
  \/ /\ state = "Held" /\ state' = "Abandoned" /\ event' = "Abandon"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
