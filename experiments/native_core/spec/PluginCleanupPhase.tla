\* GENERATED from plugin_cleanup_phase.inc -- DO NOT EDIT
\* Extend PluginCleanupPhase in a separate module for business properties.
---- MODULE PluginCleanupPhase ----

VARIABLES state, event

States == {"Available", "Retiring", "ReleasedAvailable", "ReleasedRetired"}
Events == {"Begin", "Failure", "Release"}
AllowedTerminals == {"ReleasedAvailable", "ReleasedRetired"}

Init == state = "Available" /\ event = "NONE"

Next ==
  \/ /\ state = "Available" /\ state' = "Retiring" /\ event' = "Begin"
  \/ /\ state = "Available" /\ state' = "Retiring" /\ event' = "Failure"
  \/ /\ state = "Retiring" /\ state' = "Retiring" /\ event' = "Begin"
  \/ /\ state = "Retiring" /\ state' = "Retiring" /\ event' = "Failure"
  \/ /\ state = "Available" /\ state' = "ReleasedAvailable" /\ event' = "Release"
  \/ /\ state = "Retiring" /\ state' = "ReleasedRetired" /\ event' = "Release"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
