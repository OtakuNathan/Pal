\* GENERATED from cache_paid_deadline_phase.inc -- DO NOT EDIT
\* Extend CachePaidDeadlinePhase in a separate module for business properties.
---- MODULE CachePaidDeadlinePhase ----

VARIABLES state, event

States == {"Armed", "Due", "Running", "Retiring", "Closed"}
Events == {"Due", "Retry", "Start", "Finish", "Retire"}
AllowedTerminals == {"Closed"}

Init == state = "Armed" /\ event = "NONE"

Next ==
  \/ /\ state = "Armed" /\ state' = "Due" /\ event' = "Due"
  \/ /\ state = "Armed" /\ state' = "Closed" /\ event' = "Retire"
  \/ /\ state = "Due" /\ state' = "Armed" /\ event' = "Retry"
  \/ /\ state = "Due" /\ state' = "Running" /\ event' = "Start"
  \/ /\ state = "Due" /\ state' = "Closed" /\ event' = "Retire"
  \/ /\ state = "Running" /\ state' = "Closed" /\ event' = "Finish"
  \/ /\ state = "Running" /\ state' = "Retiring" /\ event' = "Retire"
  \/ /\ state = "Retiring" /\ state' = "Closed" /\ event' = "Finish"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
