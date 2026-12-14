\* GENERATED from websocket_handle_phase.inc -- DO NOT EDIT
\* Extend WebSocketHandlePhase in a separate module for business properties.
---- MODULE WebSocketHandlePhase ----

VARIABLES state, event

States == {"Fresh", "Initializing", "Live", "Draining", "Joined"}
Events == {"Acquire", "Add", "Ready", "CloseHandle", "BeginClose", "LastClose", "Refuse"}
AllowedTerminals == {"Joined"}

Init == state = "Fresh" /\ event = "NONE"

Next ==
  \/ /\ state = "Fresh" /\ state' = "Initializing" /\ event' = "Acquire"
  \/ /\ state = "Fresh" /\ state' = "Joined" /\ event' = "Refuse"
  \/ /\ state = "Initializing" /\ state' = "Initializing" /\ event' = "Add"
  \/ /\ state = "Initializing" /\ state' = "Live" /\ event' = "Ready"
  \/ /\ state = "Initializing" /\ state' = "Draining" /\ event' = "BeginClose"
  \/ /\ state = "Live" /\ state' = "Live" /\ event' = "Add"
  \/ /\ state = "Live" /\ state' = "Live" /\ event' = "CloseHandle"
  \/ /\ state = "Live" /\ state' = "Draining" /\ event' = "BeginClose"
  \/ /\ state = "Draining" /\ state' = "Draining" /\ event' = "CloseHandle"
  \/ /\ state = "Draining" /\ state' = "Joined" /\ event' = "LastClose"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
