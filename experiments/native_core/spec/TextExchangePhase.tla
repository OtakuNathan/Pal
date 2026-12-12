\* GENERATED from text_exchange_phase.inc -- DO NOT EDIT
\* Extend TextExchangePhase in a separate module for business properties.
---- MODULE TextExchangePhase ----

VARIABLES state, event

States == {"Listening", "Taking", "Invoking", "Settling", "Closed"}
Events == {"Read", "Admit", "Refuse", "Reply", "Ack", "End", "Fail"}
AllowedTerminals == {"Closed"}

Init == state = "Listening" /\ event = "NONE"

Next ==
  \/ /\ state = "Listening" /\ state' = "Taking" /\ event' = "Read"
  \/ /\ state = "Listening" /\ state' = "Closed" /\ event' = "End"
  \/ /\ state = "Listening" /\ state' = "Closed" /\ event' = "Fail"
  \/ /\ state = "Taking" /\ state' = "Invoking" /\ event' = "Admit"
  \/ /\ state = "Taking" /\ state' = "Settling" /\ event' = "Refuse"
  \/ /\ state = "Taking" /\ state' = "Closed" /\ event' = "Fail"
  \/ /\ state = "Invoking" /\ state' = "Settling" /\ event' = "Reply"
  \/ /\ state = "Invoking" /\ state' = "Closed" /\ event' = "Fail"
  \/ /\ state = "Settling" /\ state' = "Listening" /\ event' = "Ack"
  \/ /\ state = "Settling" /\ state' = "Closed" /\ event' = "Fail"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
