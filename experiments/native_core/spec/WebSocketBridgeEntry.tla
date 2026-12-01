\* GENERATED from websocket_bridge_entry.inc -- DO NOT EDIT
\* Extend WebSocketBridgeEntry in a separate module for business properties.
---- MODULE WebSocketBridgeEntry ----

VARIABLES state, event

States == {"Open", "CancelRequested", "Detached"}
Events == {"Cancel", "Detach"}
AllowedTerminals == {"Detached"}

Init == state = "Open" /\ event = "NONE"

Next ==
  \/ /\ state = "Open" /\ state' = "CancelRequested" /\ event' = "Cancel"
  \/ /\ state = "CancelRequested" /\ state' = "CancelRequested" /\ event' = "Cancel"
  \/ /\ state = "Detached" /\ state' = "Detached" /\ event' = "Cancel"
  \/ /\ state = "CancelRequested" /\ state' = "Detached" /\ event' = "Detach"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
