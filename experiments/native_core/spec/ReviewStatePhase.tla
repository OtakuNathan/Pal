\* GENERATED from review_state_phase.inc -- DO NOT EDIT
\* Extend ReviewStatePhase in a separate module for business properties.
---- MODULE ReviewStatePhase ----

VARIABLES state, event

States == {"Reviewing", "Authorized", "Failed", "Completed"}
Events == {"Edit", "Authorize", "CompleteEmpty", "CompleteReceipt", "Fail", "Invalidate"}
AllowedTerminals == {"Completed"}

Init == state = "Reviewing" /\ event = "NONE"

Next ==
  \/ /\ state = "Reviewing" /\ state' = "Reviewing" /\ event' = "Edit"
  \/ /\ state = "Authorized" /\ state' = "Reviewing" /\ event' = "Edit"
  \/ /\ state = "Failed" /\ state' = "Reviewing" /\ event' = "Edit"
  \/ /\ state = "Reviewing" /\ state' = "Authorized" /\ event' = "Authorize"
  \/ /\ state = "Authorized" /\ state' = "Authorized" /\ event' = "Authorize"
  \/ /\ state = "Failed" /\ state' = "Authorized" /\ event' = "Authorize"
  \/ /\ state = "Reviewing" /\ state' = "Completed" /\ event' = "CompleteEmpty"
  \/ /\ state = "Authorized" /\ state' = "Completed" /\ event' = "CompleteEmpty"
  \/ /\ state = "Failed" /\ state' = "Completed" /\ event' = "CompleteEmpty"
  \/ /\ state = "Authorized" /\ state' = "Completed" /\ event' = "CompleteReceipt"
  \/ /\ state = "Failed" /\ state' = "Completed" /\ event' = "CompleteReceipt"
  \/ /\ state = "Authorized" /\ state' = "Failed" /\ event' = "Fail"
  \/ /\ state = "Reviewing" /\ state' = "Completed" /\ event' = "Invalidate"
  \/ /\ state = "Authorized" /\ state' = "Completed" /\ event' = "Invalidate"
  \/ /\ state = "Failed" /\ state' = "Completed" /\ event' = "Invalidate"
  \/ /\ state = "Completed" /\ state' = "Completed" /\ event' = "Invalidate"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
