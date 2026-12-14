\* GENERATED from file_result_slot_phase.inc -- DO NOT EDIT
\* Extend FileResultSlotPhase in a separate module for business properties.
---- MODULE FileResultSlotPhase ----

VARIABLES state, event

States == {"Free", "Reserved", "Filling", "Ready", "Taking", "Taken", "Sending", "EndQueued", "Discarding"}
Events == {"Reserve", "Fill", "Publish", "Take", "TakeDone", "SendEnd", "EndDone", "Ack", "Refuse", "Drop", "Release", "Withdraw"}
AllowedTerminals == {"Free"}

Init == state = "Free" /\ event = "NONE"

Next ==
  \/ /\ state = "Free" /\ state' = "Reserved" /\ event' = "Reserve"
  \/ /\ state = "Reserved" /\ state' = "Filling" /\ event' = "Fill"
  \/ /\ state = "Filling" /\ state' = "Ready" /\ event' = "Publish"
  \/ /\ state = "Ready" /\ state' = "Taking" /\ event' = "Take"
  \/ /\ state = "Taking" /\ state' = "Taken" /\ event' = "TakeDone"
  \/ /\ state = "Taken" /\ state' = "Sending" /\ event' = "SendEnd"
  \/ /\ state = "Sending" /\ state' = "EndQueued" /\ event' = "EndDone"
  \/ /\ state = "EndQueued" /\ state' = "Filling" /\ event' = "Ack"
  \/ /\ state = "EndQueued" /\ state' = "Taken" /\ event' = "Drop"
  \/ /\ state = "Reserved" /\ state' = "Taken" /\ event' = "Refuse"
  \/ /\ state = "Taken" /\ state' = "Free" /\ event' = "Release"
  \/ /\ state = "Reserved" /\ state' = "Discarding" /\ event' = "Withdraw"
  \/ /\ state = "Ready" /\ state' = "Discarding" /\ event' = "Withdraw"
  \/ /\ state = "Taken" /\ state' = "Discarding" /\ event' = "Withdraw"
  \/ /\ state = "Discarding" /\ state' = "Free" /\ event' = "Release"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
