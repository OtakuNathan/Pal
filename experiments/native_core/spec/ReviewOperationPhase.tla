\* GENERATED from review_operation_phase.inc -- DO NOT EDIT
\* Extend ReviewOperationPhase in a separate module for business properties.
---- MODULE ReviewOperationPhase ----

VARIABLES state, event

States == {"Idle", "Held", "Closed"}
Events == {"Enter", "Leave", "Close"}
AllowedTerminals == {"Closed"}

Init == state = "Idle" /\ event = "NONE"

Next ==
  \/ /\ state = "Idle" /\ state' = "Held" /\ event' = "Enter"
  \/ /\ state = "Held" /\ state' = "Idle" /\ event' = "Leave"
  \/ /\ state = "Idle" /\ state' = "Closed" /\ event' = "Close"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
