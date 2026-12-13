\* GENERATED from role_settings_phase.inc -- DO NOT EDIT
\* Extend RoleSettingsPhase in a separate module for business properties.
---- MODULE RoleSettingsPhase ----

VARIABLES state, event

States == {"Start", "Open", "Committed", "RolledBack"}
Events == {"Begin", "Commit", "Rollback"}
AllowedTerminals == {"Committed", "RolledBack"}

Init == state = "Start" /\ event = "NONE"

Next ==
  \/ /\ state = "Start" /\ state' = "Open" /\ event' = "Begin"
  \/ /\ state = "Open" /\ state' = "Committed" /\ event' = "Commit"
  \/ /\ state = "Open" /\ state' = "RolledBack" /\ event' = "Rollback"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
