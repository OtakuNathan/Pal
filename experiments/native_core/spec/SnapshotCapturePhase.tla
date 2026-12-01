\* GENERATED from snapshot_capture_phase.inc -- DO NOT EDIT
\* Extend SnapshotCapturePhase in a separate module for business properties.
---- MODULE SnapshotCapturePhase ----

VARIABLES state, event

States == {"Opening", "Ready", "Working", "Closed"}
Events == {"OpenOk", "StartWork", "AppendOk", "Refused", "Complete"}
AllowedTerminals == {"Closed"}

Init == state = "Opening" /\ event = "NONE"

Next ==
  \/ /\ state = "Opening" /\ state' = "Ready" /\ event' = "OpenOk"
  \/ /\ state = "Opening" /\ state' = "Closed" /\ event' = "Complete"
  \/ /\ state = "Ready" /\ state' = "Working" /\ event' = "StartWork"
  \/ /\ state = "Working" /\ state' = "Ready" /\ event' = "AppendOk"
  \/ /\ state = "Working" /\ state' = "Ready" /\ event' = "Refused"
  \/ /\ state = "Working" /\ state' = "Closed" /\ event' = "Complete"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
