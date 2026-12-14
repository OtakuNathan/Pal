\* GENERATED from generation_phase.inc -- DO NOT EDIT
\* Extend ModelGenerationPhase in a separate module for business properties.
---- MODULE ModelGenerationPhase ----

VARIABLES state, event

States == {"Candidate", "Active", "Retired", "Reclaimable"}
Events == {"Publish", "Discard", "Retire", "Reclaim"}
AllowedTerminals == {"Reclaimable"}

Init == state = "Candidate" /\ event = "NONE"

Next ==
  \/ /\ state = "Candidate" /\ state' = "Active" /\ event' = "Publish"
  \/ /\ state = "Candidate" /\ state' = "Reclaimable" /\ event' = "Discard"
  \/ /\ state = "Active" /\ state' = "Retired" /\ event' = "Retire"
  \/ /\ state = "Retired" /\ state' = "Reclaimable" /\ event' = "Reclaim"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
