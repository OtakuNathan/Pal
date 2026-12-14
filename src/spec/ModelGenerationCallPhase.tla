\* GENERATED from generation_call_phase.inc -- DO NOT EDIT
\* Extend ModelGenerationCallPhase in a separate module for business properties.
---- MODULE ModelGenerationCallPhase ----

VARIABLES state, event

States == {"Active", "Invoking", "Refreshing", "Resumed", "ResumedInvoking", "Closed"}
Events == {"Start", "Refresh", "Reopen", "Finish", "Retire"}
AllowedTerminals == {"Closed"}

Init == state = "Active" /\ event = "NONE"

Next ==
  \/ /\ state = "Active" /\ state' = "Invoking" /\ event' = "Start"
  \/ /\ state = "Active" /\ state' = "Refreshing" /\ event' = "Refresh"
  \/ /\ state = "Active" /\ state' = "Closed" /\ event' = "Finish"
  \/ /\ state = "Active" /\ state' = "Closed" /\ event' = "Retire"
  \/ /\ state = "Invoking" /\ state' = "Closed" /\ event' = "Finish"
  \/ /\ state = "Invoking" /\ state' = "Closed" /\ event' = "Retire"
  \/ /\ state = "Refreshing" /\ state' = "Resumed" /\ event' = "Reopen"
  \/ /\ state = "Refreshing" /\ state' = "Closed" /\ event' = "Finish"
  \/ /\ state = "Refreshing" /\ state' = "Closed" /\ event' = "Retire"
  \/ /\ state = "Resumed" /\ state' = "ResumedInvoking" /\ event' = "Start"
  \/ /\ state = "Resumed" /\ state' = "Closed" /\ event' = "Finish"
  \/ /\ state = "Resumed" /\ state' = "Closed" /\ event' = "Retire"
  \/ /\ state = "ResumedInvoking" /\ state' = "Closed" /\ event' = "Finish"
  \/ /\ state = "ResumedInvoking" /\ state' = "Closed" /\ event' = "Retire"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
