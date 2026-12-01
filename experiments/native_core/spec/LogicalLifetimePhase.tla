\* GENERATED from logical_lifetime_phase.inc -- DO NOT EDIT
\* Extend LogicalLifetimePhase in a separate module for business properties.
---- MODULE LogicalLifetimePhase ----

VARIABLES state, event

States == {"Live", "Retired"}
Events == {"Retire"}
AllowedTerminals == {"Retired"}

Init == state = "Live" /\ event = "NONE"

Next ==
  \/ /\ state = "Live" /\ state' = "Retired" /\ event' = "Retire"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
