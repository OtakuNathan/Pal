\* GENERATED from round_queue_phase.inc -- DO NOT EDIT
\* Extend RoundQueuePhase in a separate module for business properties.
---- MODULE RoundQueuePhase ----

VARIABLES state, event

States == {"Empty", "Queued", "Faulted"}
Events == {"Queue", "FlushJoined", "BarrierJoined", "StorageFailed", "Clear"}
AllowedTerminals == {}

Init == state = "Empty" /\ event = "NONE"

Next ==
  \/ /\ state = "Empty" /\ state' = "Queued" /\ event' = "Queue"
  \/ /\ state = "Queued" /\ state' = "Queued" /\ event' = "Queue"
  \/ /\ state = "Queued" /\ state' = "Empty" /\ event' = "FlushJoined"
  \/ /\ state = "Queued" /\ state' = "Empty" /\ event' = "BarrierJoined"
  \/ /\ state = "Queued" /\ state' = "Faulted" /\ event' = "StorageFailed"
  \/ /\ state = "Faulted" /\ state' = "Empty" /\ event' = "Clear"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
