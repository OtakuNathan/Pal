\* GENERATED from l3_binding_phase.inc -- DO NOT EDIT
\* Extend L3BindingPhase in a separate module for business properties.
---- MODULE L3BindingPhase ----

VARIABLES state, event

States == {"Idle", "Binding"}
Events == {"Begin", "Commit", "Abort"}
AllowedTerminals == {}

Init == state = "Idle" /\ event = "NONE"

Next ==
  \/ /\ state = "Idle" /\ state' = "Binding" /\ event' = "Begin"
  \/ /\ state = "Binding" /\ state' = "Idle" /\ event' = "Commit"
  \/ /\ state = "Binding" /\ state' = "Idle" /\ event' = "Abort"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
