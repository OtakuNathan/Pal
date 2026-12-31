\* GENERATED from device_mount_phase.inc -- DO NOT EDIT
\* Extend DeviceMountPhase in a separate module for business properties.
---- MODULE DeviceMountPhase ----

VARIABLES state, event

States == {"Present", "Connecting", "Initializing", "Starting", "Registering", "Active", "Stopping", "Failed"}
Events == {"Connect", "Connected", "Initialized", "Started", "Register", "Withdraw", "Stop", "Fault", "Reset"}
AllowedTerminals == {}

Init == state = "Present" /\ event = "NONE"

Next ==
  \/ /\ state = "Present" /\ state' = "Connecting" /\ event' = "Connect"
  \/ /\ state = "Connecting" /\ state' = "Initializing" /\ event' = "Connected"
  \/ /\ state = "Initializing" /\ state' = "Starting" /\ event' = "Initialized"
  \/ /\ state = "Starting" /\ state' = "Registering" /\ event' = "Started"
  \/ /\ state = "Registering" /\ state' = "Active" /\ event' = "Register"
  \/ /\ state = "Active" /\ state' = "Stopping" /\ event' = "Withdraw"
  \/ /\ state = "Connecting" /\ state' = "Stopping" /\ event' = "Withdraw"
  \/ /\ state = "Initializing" /\ state' = "Stopping" /\ event' = "Withdraw"
  \/ /\ state = "Starting" /\ state' = "Stopping" /\ event' = "Withdraw"
  \/ /\ state = "Registering" /\ state' = "Stopping" /\ event' = "Withdraw"
  \/ /\ state = "Stopping" /\ state' = "Present" /\ event' = "Stop"
  \/ /\ state = "Connecting" /\ state' = "Failed" /\ event' = "Fault"
  \/ /\ state = "Initializing" /\ state' = "Failed" /\ event' = "Fault"
  \/ /\ state = "Starting" /\ state' = "Failed" /\ event' = "Fault"
  \/ /\ state = "Registering" /\ state' = "Failed" /\ event' = "Fault"
  \/ /\ state = "Active" /\ state' = "Failed" /\ event' = "Fault"
  \/ /\ state = "Stopping" /\ state' = "Failed" /\ event' = "Fault"
  \/ /\ state = "Failed" /\ state' = "Present" /\ event' = "Reset"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
