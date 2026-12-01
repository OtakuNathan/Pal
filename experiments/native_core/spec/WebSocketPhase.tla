\* GENERATED from websocket_phase.inc -- DO NOT EDIT
\* Extend WebSocketPhase in a separate module for business properties.
---- MODULE WebSocketPhase ----

VARIABLES state, event

States == {"Fresh", "Upgrading", "Open", "Closed", "Stopping"}
Events == {"Begin", "UpgradeVerified", "Detach", "Stop"}
AllowedTerminals == {"Closed", "Stopping"}

Init == state = "Fresh" /\ event = "NONE"

Next ==
  \/ /\ state = "Fresh" /\ state' = "Upgrading" /\ event' = "Begin"
  \/ /\ state = "Upgrading" /\ state' = "Open" /\ event' = "UpgradeVerified"
  \/ /\ state = "Fresh" /\ state' = "Closed" /\ event' = "Detach"
  \/ /\ state = "Upgrading" /\ state' = "Closed" /\ event' = "Detach"
  \/ /\ state = "Open" /\ state' = "Closed" /\ event' = "Detach"
  \/ /\ state = "Closed" /\ state' = "Closed" /\ event' = "Detach"
  \/ /\ state = "Stopping" /\ state' = "Stopping" /\ event' = "Detach"
  \/ /\ state = "Fresh" /\ state' = "Stopping" /\ event' = "Stop"
  \/ /\ state = "Upgrading" /\ state' = "Stopping" /\ event' = "Stop"
  \/ /\ state = "Open" /\ state' = "Stopping" /\ event' = "Stop"
  \/ /\ state = "Closed" /\ state' = "Stopping" /\ event' = "Stop"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
