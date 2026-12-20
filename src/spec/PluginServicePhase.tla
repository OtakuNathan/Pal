\* GENERATED from plugin_service_phase.inc -- DO NOT EDIT
\* Extend PluginServicePhase in a separate module for business properties.
---- MODULE PluginServicePhase ----

VARIABLES state, event

States == {"Dormant", "Starting", "Ready", "Stopping", "Waiting", "Failed"}
Events == {"Launch", "Handshake", "Stop", "Exited", "Backoff", "Exhaust", "Retry", "Cancel"}
AllowedTerminals == {}

Init == state = "Dormant" /\ event = "NONE"

Next ==
  \/ /\ state = "Dormant" /\ state' = "Starting" /\ event' = "Launch"
  \/ /\ state = "Starting" /\ state' = "Ready" /\ event' = "Handshake"
  \/ /\ state = "Starting" /\ state' = "Stopping" /\ event' = "Stop"
  \/ /\ state = "Ready" /\ state' = "Stopping" /\ event' = "Stop"
  \/ /\ state = "Stopping" /\ state' = "Dormant" /\ event' = "Exited"
  \/ /\ state = "Starting" /\ state' = "Waiting" /\ event' = "Backoff"
  \/ /\ state = "Ready" /\ state' = "Waiting" /\ event' = "Backoff"
  \/ /\ state = "Starting" /\ state' = "Failed" /\ event' = "Exhaust"
  \/ /\ state = "Ready" /\ state' = "Failed" /\ event' = "Exhaust"
  \/ /\ state = "Waiting" /\ state' = "Failed" /\ event' = "Exhaust"
  \/ /\ state = "Waiting" /\ state' = "Starting" /\ event' = "Retry"
  \/ /\ state = "Waiting" /\ state' = "Dormant" /\ event' = "Cancel"
  \/ /\ state = "Failed" /\ state' = "Dormant" /\ event' = "Cancel"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
