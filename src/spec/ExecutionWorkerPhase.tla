\* GENERATED from worker_phase.inc -- DO NOT EDIT
\* Extend ExecutionWorkerPhase in a separate module for business properties.
---- MODULE ExecutionWorkerPhase ----

VARIABLES state, event

States == {"Queued", "Running", "CancelledQueued", "Cancelling", "Settled"}
Events == {"Claim", "Cancel", "SettleStarted", "SettleUnstarted"}
AllowedTerminals == {"Settled"}

Init == state = "Queued" /\ event = "NONE"

Next ==
  \/ /\ state = "Queued" /\ state' = "Running" /\ event' = "Claim"
  \/ /\ state = "Queued" /\ state' = "CancelledQueued" /\ event' = "Cancel"
  \/ /\ state = "Running" /\ state' = "Cancelling" /\ event' = "Cancel"
  \/ /\ state = "Queued" /\ state' = "Settled" /\ event' = "SettleUnstarted"
  \/ /\ state = "CancelledQueued" /\ state' = "Settled" /\ event' = "SettleUnstarted"
  \/ /\ state = "Running" /\ state' = "Settled" /\ event' = "SettleStarted"
  \/ /\ state = "Cancelling" /\ state' = "Settled" /\ event' = "SettleStarted"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
