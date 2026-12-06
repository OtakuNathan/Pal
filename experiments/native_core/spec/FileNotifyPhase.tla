\* GENERATED from file_notify_phase.inc -- DO NOT EDIT
\* Extend FileNotifyPhase in a separate module for business properties.
---- MODULE FileNotifyPhase ----

VARIABLES state, event

States == {"Unopened", "Opened", "Closing", "Closed"}
Events == {"Open", "Close", "Refuse", "Join"}
AllowedTerminals == {"Closed"}

Init == state = "Unopened" /\ event = "NONE"

Next ==
  \/ /\ state = "Unopened" /\ state' = "Opened" /\ event' = "Open"
  \/ /\ state = "Unopened" /\ state' = "Closed" /\ event' = "Refuse"
  \/ /\ state = "Opened" /\ state' = "Closing" /\ event' = "Close"
  \/ /\ state = "Closing" /\ state' = "Closed" /\ event' = "Join"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
