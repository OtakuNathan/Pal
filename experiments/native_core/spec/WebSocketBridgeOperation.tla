\* GENERATED from websocket_bridge_operation.inc -- DO NOT EDIT
\* Extend WebSocketBridgeOperation in a separate module for business properties.
---- MODULE WebSocketBridgeOperation ----

VARIABLES state, event

States == {"Idle", "Queued", "Lower", "Ready"}
Events == {"Queue", "Borrow", "CompleteQueued", "CompleteLower", "Take"}
AllowedTerminals == {}

Init == state = "Idle" /\ event = "NONE"

Next ==
  \/ /\ state = "Idle" /\ state' = "Queued" /\ event' = "Queue"
  \/ /\ state = "Queued" /\ state' = "Lower" /\ event' = "Borrow"
  \/ /\ state = "Queued" /\ state' = "Ready" /\ event' = "CompleteQueued"
  \/ /\ state = "Lower" /\ state' = "Ready" /\ event' = "CompleteLower"
  \/ /\ state = "Ready" /\ state' = "Idle" /\ event' = "Take"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
