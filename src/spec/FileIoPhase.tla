\* GENERATED from file_io_phase.inc -- DO NOT EDIT
\* Extend FileIoPhase in a separate module for business properties.
---- MODULE FileIoPhase ----

VARIABLES state, event

States == {"Prepared", "Queued", "Working", "Ready", "Joined"}
Events == {"Queue", "Start", "Finish", "Refuse", "Join"}
AllowedTerminals == {"Joined"}

Init == state = "Prepared" /\ event = "NONE"

Next ==
  \/ /\ state = "Prepared" /\ state' = "Queued" /\ event' = "Queue"
  \/ /\ state = "Queued" /\ state' = "Working" /\ event' = "Start"
  \/ /\ state = "Queued" /\ state' = "Ready" /\ event' = "Refuse"
  \/ /\ state = "Working" /\ state' = "Ready" /\ event' = "Finish"
  \/ /\ state = "Ready" /\ state' = "Joined" /\ event' = "Join"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
