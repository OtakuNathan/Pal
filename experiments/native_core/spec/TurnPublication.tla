\* GENERATED from turn_publication.inc -- DO NOT EDIT
\* Extend TurnPublication in a separate module for business properties.
---- MODULE TurnPublication ----

VARIABLES state, event

States == {"Prepared", "Published", "Discarded"}
Events == {"Publish", "Discard"}
AllowedTerminals == {"Published", "Discarded"}

Init == state = "Prepared" /\ event = "NONE"

Next ==
  \/ /\ state = "Prepared" /\ state' = "Published" /\ event' = "Publish"
  \/ /\ state = "Prepared" /\ state' = "Discarded" /\ event' = "Discard"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
