\* GENERATED from left_phase.inc -- DO NOT EDIT
\* Extend ModelLeftPhase in a separate module for business properties.
---- MODULE ModelLeftPhase ----

VARIABLES state, event

States == {"Empty", "Sealed"}
Events == {"Replace", "Append", "Forget"}
AllowedTerminals == {}

Init == state = "Empty" /\ event = "NONE"

Next ==
  \/ /\ state = "Empty" /\ state' = "Sealed" /\ event' = "Replace"
  \/ /\ state = "Sealed" /\ state' = "Sealed" /\ event' = "Replace"
  \/ /\ state = "Sealed" /\ state' = "Sealed" /\ event' = "Append"
  \/ /\ state = "Sealed" /\ state' = "Empty" /\ event' = "Forget"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
