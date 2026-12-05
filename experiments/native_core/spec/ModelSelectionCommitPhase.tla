\* GENERATED from model_selection_commit_phase.inc -- DO NOT EDIT
\* Extend ModelSelectionCommitPhase in a separate module for business properties.
---- MODULE ModelSelectionCommitPhase ----

VARIABLES state, event

States == {"Prepared", "AccessSettled", "TransportRetired", "SettingsAuthorized", "SettingsCommitted", "Published", "Failed"}
Events == {"Access", "Retire", "AuthorizeSettings", "CommitSettings", "Publish", "Fail"}
AllowedTerminals == {"Published", "Failed"}

Init == state = "Prepared" /\ event = "NONE"

Next ==
  \/ /\ state = "Prepared" /\ state' = "AccessSettled" /\ event' = "Access"
  \/ /\ state = "AccessSettled" /\ state' = "TransportRetired" /\ event' = "Retire"
  \/ /\ state = "TransportRetired" /\ state' = "SettingsAuthorized" /\ event' = "AuthorizeSettings"
  \/ /\ state = "SettingsAuthorized" /\ state' = "SettingsCommitted" /\ event' = "CommitSettings"
  \/ /\ state = "SettingsCommitted" /\ state' = "Published" /\ event' = "Publish"
  \/ /\ state = "Prepared" /\ state' = "Failed" /\ event' = "Fail"
  \/ /\ state = "AccessSettled" /\ state' = "Failed" /\ event' = "Fail"
  \/ /\ state = "TransportRetired" /\ state' = "Failed" /\ event' = "Fail"
  \/ /\ state = "SettingsAuthorized" /\ state' = "Failed" /\ event' = "Fail"
  \/ /\ state = "SettingsCommitted" /\ state' = "Failed" /\ event' = "Fail"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
