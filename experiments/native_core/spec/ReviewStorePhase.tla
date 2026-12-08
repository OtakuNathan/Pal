\* GENERATED from review_store_phase.inc -- DO NOT EDIT
\* Extend ReviewStorePhase in a separate module for business properties.
---- MODULE ReviewStorePhase ----

VARIABLES state, event

States == {"Idle", "Active"}
Events == {"Begin", "Commit", "Abort"}
AllowedTerminals == {}

Init == state = "Idle" /\ event = "NONE"

Next ==
  \/ /\ state = "Idle" /\ state' = "Active" /\ event' = "Begin"
  \/ /\ state = "Active" /\ state' = "Idle" /\ event' = "Commit"
  \/ /\ state = "Active" /\ state' = "Idle" /\ event' = "Abort"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
