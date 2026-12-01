\* GENERATED from round_phase.inc -- DO NOT EDIT
\* Extend HistoryRoundPhase in a separate module for business properties.
---- MODULE HistoryRoundPhase ----

VARIABLES state, event

States == {"Idle", "Open"}
Events == {"Start", "Update", "Advance", "Retire"}
AllowedTerminals == {}

Init == state = "Idle" /\ event = "NONE"

Next ==
  \/ /\ state = "Idle" /\ state' = "Open" /\ event' = "Start"
  \/ /\ state = "Open" /\ state' = "Open" /\ event' = "Update"
  \/ /\ state = "Open" /\ state' = "Open" /\ event' = "Advance"
  \/ /\ state = "Open" /\ state' = "Idle" /\ event' = "Retire"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
