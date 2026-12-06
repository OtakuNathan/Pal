\* GENERATED from file_commit_phase.inc -- DO NOT EDIT
\* Extend FileCommitPhase in a separate module for business properties.
---- MODULE FileCommitPhase ----

VARIABLES state, event

States == {"Prepared", "Queued", "Working", "Written", "Validated", "Replaced", "Synced", "Ready", "Joined"}
Events == {"Queue", "Start", "Write", "Validate", "Replace", "Sync", "Finish", "Fail", "Join"}
AllowedTerminals == {"Joined"}

Init == state = "Prepared" /\ event = "NONE"

Next ==
  \/ /\ state = "Prepared" /\ state' = "Queued" /\ event' = "Queue"
  \/ /\ state = "Prepared" /\ state' = "Ready" /\ event' = "Fail"
  \/ /\ state = "Queued" /\ state' = "Working" /\ event' = "Start"
  \/ /\ state = "Queued" /\ state' = "Ready" /\ event' = "Fail"
  \/ /\ state = "Working" /\ state' = "Written" /\ event' = "Write"
  \/ /\ state = "Working" /\ state' = "Ready" /\ event' = "Fail"
  \/ /\ state = "Written" /\ state' = "Validated" /\ event' = "Validate"
  \/ /\ state = "Written" /\ state' = "Ready" /\ event' = "Fail"
  \/ /\ state = "Validated" /\ state' = "Replaced" /\ event' = "Replace"
  \/ /\ state = "Validated" /\ state' = "Ready" /\ event' = "Fail"
  \/ /\ state = "Replaced" /\ state' = "Synced" /\ event' = "Sync"
  \/ /\ state = "Replaced" /\ state' = "Ready" /\ event' = "Finish"
  \/ /\ state = "Replaced" /\ state' = "Ready" /\ event' = "Fail"
  \/ /\ state = "Synced" /\ state' = "Ready" /\ event' = "Finish"
  \/ /\ state = "Synced" /\ state' = "Ready" /\ event' = "Fail"
  \/ /\ state = "Ready" /\ state' = "Joined" /\ event' = "Join"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
