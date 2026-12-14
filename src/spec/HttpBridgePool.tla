\* GENERATED from http_bridge_pool.inc -- DO NOT EDIT
\* Extend HttpBridgePool in a separate module for business properties.
---- MODULE HttpBridgePool ----

VARIABLES state, event

States == {"Open", "Retired"}
Events == {"Retire"}
AllowedTerminals == {"Retired"}

Init == state = "Open" /\ event = "NONE"

Next ==
  \/ /\ state = "Open" /\ state' = "Retired" /\ event' = "Retire"
  \/ /\ state = "Retired" /\ state' = "Retired" /\ event' = "Retire"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
