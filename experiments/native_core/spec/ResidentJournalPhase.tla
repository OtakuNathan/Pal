\* GENERATED from journal_phase.inc -- DO NOT EDIT
\* Extend ResidentJournalPhase in a separate module for business properties.
---- MODULE ResidentJournalPhase ----

VARIABLES state, event

States == {"Cold", "Ready", "Uncertain", "Faulted", "Closed"}
Events == {"Load", "Commit", "Unknown", "Fault", "ResetCommit", "ResetUnknown", "Close"}
AllowedTerminals == {"Closed"}

Init == state = "Cold" /\ event = "NONE"

Next ==
  \/ /\ state = "Cold" /\ state' = "Ready" /\ event' = "Load"
  \/ /\ state = "Ready" /\ state' = "Ready" /\ event' = "Load"
  \/ /\ state = "Uncertain" /\ state' = "Ready" /\ event' = "Load"
  \/ /\ state = "Faulted" /\ state' = "Ready" /\ event' = "Load"
  \/ /\ state = "Cold" /\ state' = "Faulted" /\ event' = "Fault"
  \/ /\ state = "Ready" /\ state' = "Faulted" /\ event' = "Fault"
  \/ /\ state = "Uncertain" /\ state' = "Faulted" /\ event' = "Fault"
  \/ /\ state = "Faulted" /\ state' = "Faulted" /\ event' = "Fault"
  \/ /\ state = "Ready" /\ state' = "Ready" /\ event' = "Commit"
  \/ /\ state = "Ready" /\ state' = "Uncertain" /\ event' = "Unknown"
  \/ /\ state = "Cold" /\ state' = "Ready" /\ event' = "ResetCommit"
  \/ /\ state = "Ready" /\ state' = "Ready" /\ event' = "ResetCommit"
  \/ /\ state = "Uncertain" /\ state' = "Ready" /\ event' = "ResetCommit"
  \/ /\ state = "Faulted" /\ state' = "Ready" /\ event' = "ResetCommit"
  \/ /\ state = "Cold" /\ state' = "Uncertain" /\ event' = "ResetUnknown"
  \/ /\ state = "Ready" /\ state' = "Uncertain" /\ event' = "ResetUnknown"
  \/ /\ state = "Uncertain" /\ state' = "Uncertain" /\ event' = "ResetUnknown"
  \/ /\ state = "Faulted" /\ state' = "Uncertain" /\ event' = "ResetUnknown"
  \/ /\ state = "Cold" /\ state' = "Closed" /\ event' = "Close"
  \/ /\ state = "Ready" /\ state' = "Closed" /\ event' = "Close"
  \/ /\ state = "Uncertain" /\ state' = "Closed" /\ event' = "Close"
  \/ /\ state = "Faulted" /\ state' = "Closed" /\ event' = "Close"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
