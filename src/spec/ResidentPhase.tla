\* GENERATED from resident_phase.inc -- DO NOT EDIT
\* Extend ResidentPhase in a separate module for business properties.
---- MODULE ResidentPhase ----

VARIABLES state, event

States == {"Idle", "Running", "Finalizing"}
Events == {"Admit", "ProgramFinished", "Cancel", "TaskFinished", "EffectCompletion"}
AllowedTerminals == {}

Init == state = "Idle" /\ event = "NONE"

Next ==
  \/ /\ state = "Idle" /\ state' = "Running" /\ event' = "Admit"
  \/ /\ state = "Running" /\ state' = "Finalizing" /\ event' = "ProgramFinished"
  \/ /\ state = "Running" /\ state' = "Finalizing" /\ event' = "Cancel"
  \/ /\ state = "Finalizing" /\ state' = "Finalizing" /\ event' = "ProgramFinished"
  \/ /\ state = "Finalizing" /\ state' = "Finalizing" /\ event' = "Cancel"
  \/ /\ state = "Finalizing" /\ state' = "Idle" /\ event' = "TaskFinished"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
