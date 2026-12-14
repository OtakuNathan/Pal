\* GENERATED from host_stream_phase.inc -- DO NOT EDIT
\* Extend ModelHostStreamPhase in a separate module for business properties.
---- MODULE ModelHostStreamPhase ----

VARIABLES state, event

States == {"Prepared", "Open", "Pulling", "Closing", "Closed"}
Events == {"Publish", "Refuse", "BeginPull", "PullJoined", "BeginClose", "CloseFailed", "Join"}
AllowedTerminals == {"Closed"}

Init == state = "Prepared" /\ event = "NONE"

Next ==
  \/ /\ state = "Prepared" /\ state' = "Open" /\ event' = "Publish"
  \/ /\ state = "Prepared" /\ state' = "Closed" /\ event' = "Refuse"
  \/ /\ state = "Open" /\ state' = "Pulling" /\ event' = "BeginPull"
  \/ /\ state = "Pulling" /\ state' = "Open" /\ event' = "PullJoined"
  \/ /\ state = "Open" /\ state' = "Closing" /\ event' = "BeginClose"
  \/ /\ state = "Closing" /\ state' = "Open" /\ event' = "CloseFailed"
  \/ /\ state = "Closing" /\ state' = "Closed" /\ event' = "Join"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
