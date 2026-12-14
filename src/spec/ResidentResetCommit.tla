\* GENERATED from reset_commit_phase.inc -- DO NOT EDIT
\* Extend ResidentResetCommit in a separate module for business properties.
---- MODULE ResidentResetCommit ----

VARIABLES state, event

States == {"New", "Guarded", "PriorJoined", "Staged", "Targeted", "Committed", "Done", "Failed"}
Events == {"Guard", "Prior", "Stage", "Target", "Commit", "Reconcile", "Fail"}
AllowedTerminals == {"Done", "Failed"}

Init == state = "New" /\ event = "NONE"

Next ==
  \/ /\ state = "New" /\ state' = "Guarded" /\ event' = "Guard"
  \/ /\ state = "Guarded" /\ state' = "PriorJoined" /\ event' = "Prior"
  \/ /\ state = "PriorJoined" /\ state' = "Staged" /\ event' = "Stage"
  \/ /\ state = "Staged" /\ state' = "Targeted" /\ event' = "Target"
  \/ /\ state = "Targeted" /\ state' = "Committed" /\ event' = "Commit"
  \/ /\ state = "Committed" /\ state' = "Done" /\ event' = "Reconcile"
  \/ /\ state = "New" /\ state' = "Failed" /\ event' = "Fail"
  \/ /\ state = "Guarded" /\ state' = "Failed" /\ event' = "Fail"
  \/ /\ state = "PriorJoined" /\ state' = "Failed" /\ event' = "Fail"
  \/ /\ state = "Staged" /\ state' = "Failed" /\ event' = "Fail"
  \/ /\ state = "Targeted" /\ state' = "Failed" /\ event' = "Fail"
  \/ /\ state = "Committed" /\ state' = "Failed" /\ event' = "Fail"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
