\* GENERATED from observation_slot.inc -- DO NOT EDIT
\* Extend ModelObservationSlot in a separate module for business properties.
---- MODULE ModelObservationSlot ----

VARIABLES state, event

States == {"Idle", "Pending", "Closed"}
Events == {"Admit", "Join", "Refuse", "Abandon", "Close"}
AllowedTerminals == {"Closed"}

Init == state = "Idle" /\ event = "NONE"

Next ==
  \/ /\ state = "Idle" /\ state' = "Pending" /\ event' = "Admit"
  \/ /\ state = "Pending" /\ state' = "Idle" /\ event' = "Join"
  \/ /\ state = "Pending" /\ state' = "Idle" /\ event' = "Refuse"
  \/ /\ state = "Pending" /\ state' = "Closed" /\ event' = "Abandon"
  \/ /\ state = "Idle" /\ state' = "Closed" /\ event' = "Close"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
