\* GENERATED from snapshot_ref_phase.inc -- DO NOT EDIT
\* Extend SnapshotRefPhase in a separate module for business properties.
---- MODULE SnapshotRefPhase ----

VARIABLES state, event

States == {"Live", "Retiring", "Retired"}
Events == {"Claim", "Retry", "Finish"}
AllowedTerminals == {"Retired"}

Init == state = "Live" /\ event = "NONE"

Next ==
  \/ /\ state = "Live" /\ state' = "Retiring" /\ event' = "Claim"
  \/ /\ state = "Retiring" /\ state' = "Live" /\ event' = "Retry"
  \/ /\ state = "Retiring" /\ state' = "Retired" /\ event' = "Finish"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
