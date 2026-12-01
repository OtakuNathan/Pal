\* GENERATED from semantic_draft_phase.inc -- DO NOT EDIT
\* Extend SemanticDraftPhase in a separate module for business properties.
---- MODULE SemanticDraftPhase ----

VARIABLES state, event

States == {"Open", "Finished", "Sealed", "Refused"}
Events == {"Write", "Commit", "Identity", "Mark", "Seal", "Refuse"}
AllowedTerminals == {"Sealed", "Refused"}

Init == state = "Open" /\ event = "NONE"

Next ==
  \/ /\ state = "Open" /\ state' = "Open" /\ event' = "Write"
  \/ /\ state = "Open" /\ state' = "Open" /\ event' = "Commit"
  \/ /\ state = "Finished" /\ state' = "Finished" /\ event' = "Commit"
  \/ /\ state = "Open" /\ state' = "Open" /\ event' = "Identity"
  \/ /\ state = "Finished" /\ state' = "Finished" /\ event' = "Identity"
  \/ /\ state = "Open" /\ state' = "Finished" /\ event' = "Mark"
  \/ /\ state = "Finished" /\ state' = "Finished" /\ event' = "Mark"
  \/ /\ state = "Finished" /\ state' = "Sealed" /\ event' = "Seal"
  \/ /\ state = "Open" /\ state' = "Refused" /\ event' = "Refuse"
  \/ /\ state = "Finished" /\ state' = "Refused" /\ event' = "Refuse"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
