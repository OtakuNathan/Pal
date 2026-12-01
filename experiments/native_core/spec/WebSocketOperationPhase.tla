\* GENERATED from websocket_operation_phase.inc -- DO NOT EDIT
\* Extend WebSocketOperationPhase in a separate module for business properties.
---- MODULE WebSocketOperationPhase ----

VARIABLES state, event

States == {"Idle", "Reserved", "Active", "Ready", "Retired"}
Events == {"Reserve", "Start", "Finish", "Deliver", "Retire"}
AllowedTerminals == {"Retired"}

Init == state = "Idle" /\ event = "NONE"

Next ==
  \/ /\ state = "Idle" /\ state' = "Reserved" /\ event' = "Reserve"
  \/ /\ state = "Reserved" /\ state' = "Active" /\ event' = "Start"
  \/ /\ state = "Reserved" /\ state' = "Ready" /\ event' = "Finish"
  \/ /\ state = "Active" /\ state' = "Ready" /\ event' = "Finish"
  \/ /\ state = "Ready" /\ state' = "Idle" /\ event' = "Deliver"
  \/ /\ state = "Idle" /\ state' = "Retired" /\ event' = "Retire"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
