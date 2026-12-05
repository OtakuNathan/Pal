\* GENERATED from recovery_budget_phase.inc -- DO NOT EDIT
\* Extend ModelRecoveryBudgetPhase in a separate module for business properties.
---- MODULE ModelRecoveryBudgetPhase ----

VARIABLES state, event

States == {"Opening", "Counting", "Joined", "Ready", "Refused", "Consumed"}
Events == {"LocalAllowed", "LocalRefused", "NeedCount", "CountJoined", "CountAllowed", "CountRefused", "Consume"}
AllowedTerminals == {"Refused", "Consumed"}

Init == state = "Opening" /\ event = "NONE"

Next ==
  \/ /\ state = "Opening" /\ state' = "Ready" /\ event' = "LocalAllowed"
  \/ /\ state = "Opening" /\ state' = "Refused" /\ event' = "LocalRefused"
  \/ /\ state = "Opening" /\ state' = "Counting" /\ event' = "NeedCount"
  \/ /\ state = "Counting" /\ state' = "Joined" /\ event' = "CountJoined"
  \/ /\ state = "Joined" /\ state' = "Ready" /\ event' = "CountAllowed"
  \/ /\ state = "Joined" /\ state' = "Refused" /\ event' = "CountRefused"
  \/ /\ state = "Ready" /\ state' = "Consumed" /\ event' = "Consume"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
