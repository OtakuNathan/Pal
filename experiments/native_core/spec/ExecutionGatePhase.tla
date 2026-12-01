\* GENERATED from lifecycle_gate_phase.inc -- DO NOT EDIT
\* Extend ExecutionGatePhase in a separate module for business properties.
---- MODULE ExecutionGatePhase ----

VARIABLES state, event

States == {"Idle", "Shared", "Exclusive"}
Events == {"FirstReader", "MoreReader", "ReleaseReader", "LastReader", "Writer", "ReleaseWriter"}
AllowedTerminals == {}

Init == state = "Idle" /\ event = "NONE"

Next ==
  \/ /\ state = "Idle" /\ state' = "Shared" /\ event' = "FirstReader"
  \/ /\ state = "Shared" /\ state' = "Shared" /\ event' = "MoreReader"
  \/ /\ state = "Shared" /\ state' = "Shared" /\ event' = "ReleaseReader"
  \/ /\ state = "Shared" /\ state' = "Idle" /\ event' = "LastReader"
  \/ /\ state = "Idle" /\ state' = "Exclusive" /\ event' = "Writer"
  \/ /\ state = "Exclusive" /\ state' = "Idle" /\ event' = "ReleaseWriter"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
