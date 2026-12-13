\* GENERATED from local_process_phase.inc -- DO NOT EDIT
\* Extend LocalProcessPhase in a separate module for business properties.
---- MODULE LocalProcessPhase ----

VARIABLES state, event

States == {"Ready", "Launching", "Running", "Stopping", "Collecting", "Settled"}
Events == {"Submit", "Refuse", "Spawn", "Stop", "Reap", "Deliver"}
AllowedTerminals == {"Settled"}

Init == state = "Ready" /\ event = "NONE"

Next ==
  \/ /\ state = "Ready" /\ state' = "Launching" /\ event' = "Submit"
  \/ /\ state = "Ready" /\ state' = "Settled" /\ event' = "Refuse"
  \/ /\ state = "Launching" /\ state' = "Settled" /\ event' = "Refuse"
  \/ /\ state = "Launching" /\ state' = "Running" /\ event' = "Spawn"
  \/ /\ state = "Running" /\ state' = "Stopping" /\ event' = "Stop"
  \/ /\ state = "Running" /\ state' = "Collecting" /\ event' = "Reap"
  \/ /\ state = "Stopping" /\ state' = "Collecting" /\ event' = "Reap"
  \/ /\ state = "Collecting" /\ state' = "Settled" /\ event' = "Deliver"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
