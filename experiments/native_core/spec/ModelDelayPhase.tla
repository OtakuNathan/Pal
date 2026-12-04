\* GENERATED from model_delay_phase.inc -- DO NOT EDIT
\* Extend ModelDelayPhase in a separate module for business properties.
---- MODULE ModelDelayPhase ----

VARIABLES state, event

States == {"Scheduled", "Closing", "Ready", "Consumed"}
Events == {"Expire", "Cancel", "Fail", "Join", "Consume"}
AllowedTerminals == {"Consumed"}

Init == state = "Scheduled" /\ event = "NONE"

Next ==
  \/ /\ state = "Scheduled" /\ state' = "Closing" /\ event' = "Expire"
  \/ /\ state = "Scheduled" /\ state' = "Closing" /\ event' = "Cancel"
  \/ /\ state = "Scheduled" /\ state' = "Closing" /\ event' = "Fail"
  \/ /\ state = "Closing" /\ state' = "Ready" /\ event' = "Join"
  \/ /\ state = "Ready" /\ state' = "Consumed" /\ event' = "Consume"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
