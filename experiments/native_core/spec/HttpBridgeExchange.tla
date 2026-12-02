\* GENERATED from http_bridge_exchange.inc -- DO NOT EDIT
\* Extend HttpBridgeExchange in a separate module for business properties.
---- MODULE HttpBridgeExchange ----

VARIABLES state, event

States == {"Staged", "Active", "Settled"}
Events == {"Submit", "Settle"}
AllowedTerminals == {"Settled"}

Init == state = "Staged" /\ event = "NONE"

Next ==
  \/ /\ state = "Staged" /\ state' = "Active" /\ event' = "Submit"
  \/ /\ state = "Staged" /\ state' = "Settled" /\ event' = "Settle"
  \/ /\ state = "Active" /\ state' = "Settled" /\ event' = "Settle"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
