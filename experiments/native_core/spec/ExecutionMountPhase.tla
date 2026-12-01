\* GENERATED from mount_phase.inc -- DO NOT EDIT
\* Extend ExecutionMountPhase in a separate module for business properties.
---- MODULE ExecutionMountPhase ----

VARIABLES state, event

States == {"Prepared", "Published", "Private", "Revoked"}
Events == {"Publish", "ActivatePrivate", "Revoke"}
AllowedTerminals == {"Revoked"}

Init == state = "Prepared" /\ event = "NONE"

Next ==
  \/ /\ state = "Prepared" /\ state' = "Published" /\ event' = "Publish"
  \/ /\ state = "Prepared" /\ state' = "Private" /\ event' = "ActivatePrivate"
  \/ /\ state = "Prepared" /\ state' = "Revoked" /\ event' = "Revoke"
  \/ /\ state = "Published" /\ state' = "Revoked" /\ event' = "Revoke"
  \/ /\ state = "Private" /\ state' = "Revoked" /\ event' = "Revoke"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
