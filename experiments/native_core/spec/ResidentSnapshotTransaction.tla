\* GENERATED from snapshot_transaction.inc -- DO NOT EDIT
\* Extend ResidentSnapshotTransaction in a separate module for business properties.
---- MODULE ResidentSnapshotTransaction ----

VARIABLES state, event

States == {"New", "Capture", "Prepare", "Install", "Finish", "Reset", "Done", "Failed"}
Events == {"StartCapture", "StartRestore", "StartReset", "Advance", "Fail"}
AllowedTerminals == {"Done", "Failed"}

Init == state = "New" /\ event = "NONE"

Next ==
  \/ /\ state = "New" /\ state' = "Capture" /\ event' = "StartCapture"
  \/ /\ state = "New" /\ state' = "Prepare" /\ event' = "StartRestore"
  \/ /\ state = "New" /\ state' = "Reset" /\ event' = "StartReset"
  \/ /\ state = "New" /\ state' = "Failed" /\ event' = "Fail"
  \/ /\ state = "Capture" /\ state' = "Done" /\ event' = "Advance"
  \/ /\ state = "Capture" /\ state' = "Failed" /\ event' = "Fail"
  \/ /\ state = "Prepare" /\ state' = "Install" /\ event' = "Advance"
  \/ /\ state = "Prepare" /\ state' = "Failed" /\ event' = "Fail"
  \/ /\ state = "Install" /\ state' = "Finish" /\ event' = "Advance"
  \/ /\ state = "Install" /\ state' = "Failed" /\ event' = "Fail"
  \/ /\ state = "Finish" /\ state' = "Done" /\ event' = "Advance"
  \/ /\ state = "Finish" /\ state' = "Failed" /\ event' = "Fail"
  \/ /\ state = "Reset" /\ state' = "Done" /\ event' = "Advance"
  \/ /\ state = "Reset" /\ state' = "Failed" /\ event' = "Fail"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
