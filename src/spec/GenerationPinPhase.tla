\* GENERATED from generation_pin_phase.inc -- DO NOT EDIT
\* Extend GenerationPinPhase in a separate module for business properties.
---- MODULE GenerationPinPhase ----

VARIABLES state, event

States == {"Absent", "Live", "Released"}
Events == {"Acquire", "Release"}
AllowedTerminals == {"Released"}

Init == state = "Absent" /\ event = "NONE"

Next ==
  \/ /\ state = "Absent" /\ state' = "Live" /\ event' = "Acquire"
  \/ /\ state = "Live" /\ state' = "Live" /\ event' = "Acquire"
  \/ /\ state = "Absent" /\ state' = "Absent" /\ event' = "Release"
  \/ /\ state = "Live" /\ state' = "Released" /\ event' = "Release"
  \/ /\ state = "Released" /\ state' = "Released" /\ event' = "Release"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
