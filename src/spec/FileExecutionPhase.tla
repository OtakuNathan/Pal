\* GENERATED from file_execution_phase.inc -- DO NOT EDIT
\* Extend FileExecutionPhase in a separate module for business properties.
---- MODULE FileExecutionPhase ----

VARIABLES state, event

States == {"Queued", "Running", "Ready", "Detached", "Ack", "Done"}
Events == {"Start", "Complete", "Continue", "Finish", "Drop"}
AllowedTerminals == {"Done"}

Init == state = "Queued" /\ event = "NONE"

Next ==
  \/ /\ state = "Queued" /\ state' = "Running" /\ event' = "Start"
  \/ /\ state = "Queued" /\ state' = "Ready" /\ event' = "Complete"
  \/ /\ state = "Running" /\ state' = "Ready" /\ event' = "Complete"
  \/ /\ state = "Ready" /\ state' = "Running" /\ event' = "Continue"
  \/ /\ state = "Ready" /\ state' = "Ack" /\ event' = "Finish"
  \/ /\ state = "Queued" /\ state' = "Done" /\ event' = "Drop"
  \/ /\ state = "Running" /\ state' = "Detached" /\ event' = "Drop"
  \/ /\ state = "Detached" /\ state' = "Done" /\ event' = "Complete"
  \/ /\ state = "Ready" /\ state' = "Done" /\ event' = "Drop"
  \/ /\ state = "Ack" /\ state' = "Done" /\ event' = "Drop"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
