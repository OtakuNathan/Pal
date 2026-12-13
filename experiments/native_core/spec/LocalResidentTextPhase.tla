\* GENERATED from local_resident_text_phase.inc -- DO NOT EDIT
\* Extend LocalResidentTextPhase in a separate module for business properties.
---- MODULE LocalResidentTextPhase ----

VARIABLES state, event

States == {"Fresh", "Serving", "Draining", "Closing", "Closed"}
Events == {"Start", "Stop", "Close", "Joined"}
AllowedTerminals == {"Closed"}

Init == state = "Fresh" /\ event = "NONE"

Next ==
  \/ /\ state = "Fresh" /\ state' = "Serving" /\ event' = "Start"
  \/ /\ state = "Fresh" /\ state' = "Draining" /\ event' = "Stop"
  \/ /\ state = "Serving" /\ state' = "Draining" /\ event' = "Stop"
  \/ /\ state = "Draining" /\ state' = "Closing" /\ event' = "Close"
  \/ /\ state = "Closing" /\ state' = "Closed" /\ event' = "Joined"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
