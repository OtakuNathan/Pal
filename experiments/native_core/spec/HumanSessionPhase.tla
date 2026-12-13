\* GENERATED from human_session_phase.inc -- DO NOT EDIT
\* Extend HumanSessionPhase in a separate module for business properties.
---- MODULE HumanSessionPhase ----

VARIABLES state, event

States == {"Fresh", "Prepared", "Initialized", "Ready", "Consuming", "Closed"}
Events == {"Configure", "Initialize", "Activate", "Consume", "Finish", "Close"}
AllowedTerminals == {"Closed"}

Init == state = "Fresh" /\ event = "NONE"

Next ==
  \/ /\ state = "Fresh" /\ state' = "Prepared" /\ event' = "Configure"
  \/ /\ state = "Prepared" /\ state' = "Initialized" /\ event' = "Initialize"
  \/ /\ state = "Initialized" /\ state' = "Ready" /\ event' = "Activate"
  \/ /\ state = "Ready" /\ state' = "Consuming" /\ event' = "Consume"
  \/ /\ state = "Consuming" /\ state' = "Ready" /\ event' = "Finish"
  \/ /\ state = "Fresh" /\ state' = "Closed" /\ event' = "Close"
  \/ /\ state = "Prepared" /\ state' = "Closed" /\ event' = "Close"
  \/ /\ state = "Initialized" /\ state' = "Closed" /\ event' = "Close"
  \/ /\ state = "Ready" /\ state' = "Closed" /\ event' = "Close"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
