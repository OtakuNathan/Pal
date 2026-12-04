\* GENERATED from round_resource_phase.inc -- DO NOT EDIT
\* Extend RoundResourcePhase in a separate module for business properties.
---- MODULE RoundResourcePhase ----

VARIABLES state, event

States == {"Fresh", "Generating", "Ready", "Accepting", "Closed"}
Events == {"Begin", "Complete", "Accept", "Close"}
AllowedTerminals == {"Closed"}

Init == state = "Fresh" /\ event = "NONE"

Next ==
  \/ /\ state = "Fresh" /\ state' = "Generating" /\ event' = "Begin"
  \/ /\ state = "Generating" /\ state' = "Ready" /\ event' = "Complete"
  \/ /\ state = "Ready" /\ state' = "Accepting" /\ event' = "Accept"
  \/ /\ state = "Fresh" /\ state' = "Closed" /\ event' = "Close"
  \/ /\ state = "Generating" /\ state' = "Closed" /\ event' = "Close"
  \/ /\ state = "Ready" /\ state' = "Closed" /\ event' = "Close"
  \/ /\ state = "Accepting" /\ state' = "Closed" /\ event' = "Close"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
