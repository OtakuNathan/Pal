\* GENERATED from generation_budget_phase.inc -- DO NOT EDIT
\* Extend ModelGenerationBudgetPhase in a separate module for business properties.
---- MODULE ModelGenerationBudgetPhase ----

VARIABLES state, event

States == {"Unprepared", "NeedCount", "Counting", "Ready", "Compact", "Refused"}
Events == {"Probe", "StartCount", "Fits", "OverBudget", "Refuse"}
AllowedTerminals == {"Ready", "Compact", "Refused"}

Init == state = "Unprepared" /\ event = "NONE"

Next ==
  \/ /\ state = "Unprepared" /\ state' = "NeedCount" /\ event' = "Probe"
  \/ /\ state = "Unprepared" /\ state' = "Ready" /\ event' = "Fits"
  \/ /\ state = "Unprepared" /\ state' = "Compact" /\ event' = "OverBudget"
  \/ /\ state = "Unprepared" /\ state' = "Refused" /\ event' = "Refuse"
  \/ /\ state = "NeedCount" /\ state' = "Counting" /\ event' = "StartCount"
  \/ /\ state = "NeedCount" /\ state' = "Refused" /\ event' = "Refuse"
  \/ /\ state = "Counting" /\ state' = "Ready" /\ event' = "Fits"
  \/ /\ state = "Counting" /\ state' = "Compact" /\ event' = "OverBudget"
  \/ /\ state = "Counting" /\ state' = "Refused" /\ event' = "Refuse"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
