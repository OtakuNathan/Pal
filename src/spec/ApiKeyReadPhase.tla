\* GENERATED from api_key_read_phase.inc -- DO NOT EDIT
\* Extend ApiKeyReadPhase in a separate module for business properties.
---- MODULE ApiKeyReadPhase ----

VARIABLES state, event

States == {"Acquiring", "Releasing", "Joined"}
Events == {"AcquireFailed", "Acquired", "Settled"}
AllowedTerminals == {"Joined"}

Init == state = "Acquiring" /\ event = "NONE"

Next ==
  \/ /\ state = "Acquiring" /\ state' = "Joined" /\ event' = "AcquireFailed"
  \/ /\ state = "Acquiring" /\ state' = "Releasing" /\ event' = "Acquired"
  \/ /\ state = "Releasing" /\ state' = "Joined" /\ event' = "Settled"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
