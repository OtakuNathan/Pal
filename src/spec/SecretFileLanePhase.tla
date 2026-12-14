\* GENERATED from secret_file_lane_phase.inc -- DO NOT EDIT
\* Extend SecretFileLanePhase in a separate module for business properties.
---- MODULE SecretFileLanePhase ----

VARIABLES state, event

States == {"Idle", "Reading", "Waiting", "Held", "Finishing", "Closed"}
Events == {"Acquire", "Opened", "ReadFailed", "ReadBusy", "Retry", "WaitFailed", "Abandon", "Finish", "Finished", "Close"}
AllowedTerminals == {"Closed"}

Init == state = "Idle" /\ event = "NONE"

Next ==
  \/ /\ state = "Idle" /\ state' = "Reading" /\ event' = "Acquire"
  \/ /\ state = "Reading" /\ state' = "Held" /\ event' = "Opened"
  \/ /\ state = "Reading" /\ state' = "Idle" /\ event' = "ReadFailed"
  \/ /\ state = "Reading" /\ state' = "Waiting" /\ event' = "ReadBusy"
  \/ /\ state = "Waiting" /\ state' = "Reading" /\ event' = "Retry"
  \/ /\ state = "Waiting" /\ state' = "Idle" /\ event' = "WaitFailed"
  \/ /\ state = "Held" /\ state' = "Idle" /\ event' = "Abandon"
  \/ /\ state = "Held" /\ state' = "Finishing" /\ event' = "Finish"
  \/ /\ state = "Finishing" /\ state' = "Idle" /\ event' = "Finished"
  \/ /\ state = "Idle" /\ state' = "Closed" /\ event' = "Close"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
