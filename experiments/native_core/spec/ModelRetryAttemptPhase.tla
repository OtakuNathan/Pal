\* GENERATED from retry_attempt_phase.inc -- DO NOT EDIT
\* Extend ModelRetryAttemptPhase in a separate module for business properties.
---- MODULE ModelRetryAttemptPhase ----

VARIABLES state, event

States == {"Opening", "Active", "JoiningRejected", "Ready", "Waiting", "Terminal", "Retired"}
Events == {"Opened", "RejectedBeforeOpen", "Refused", "Rejected", "Completed", "JoinedRejected", "JoinFailed", "BeginDelay", "Elapsed", "DelayFailed", "Abandon", "Retire"}
AllowedTerminals == {"Retired"}

Init == state = "Opening" /\ event = "NONE"

Next ==
  \/ /\ state = "Opening" /\ state' = "Active" /\ event' = "Opened"
  \/ /\ state = "Opening" /\ state' = "Ready" /\ event' = "RejectedBeforeOpen"
  \/ /\ state = "Opening" /\ state' = "Terminal" /\ event' = "Refused"
  \/ /\ state = "Active" /\ state' = "JoiningRejected" /\ event' = "Rejected"
  \/ /\ state = "Active" /\ state' = "Terminal" /\ event' = "Completed"
  \/ /\ state = "JoiningRejected" /\ state' = "Ready" /\ event' = "JoinedRejected"
  \/ /\ state = "JoiningRejected" /\ state' = "Terminal" /\ event' = "JoinFailed"
  \/ /\ state = "Ready" /\ state' = "Waiting" /\ event' = "BeginDelay"
  \/ /\ state = "Ready" /\ state' = "Terminal" /\ event' = "Abandon"
  \/ /\ state = "Waiting" /\ state' = "Opening" /\ event' = "Elapsed"
  \/ /\ state = "Waiting" /\ state' = "Terminal" /\ event' = "DelayFailed"
  \/ /\ state = "Active" /\ state' = "Retired" /\ event' = "Retire"
  \/ /\ state = "Terminal" /\ state' = "Retired" /\ event' = "Retire"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
