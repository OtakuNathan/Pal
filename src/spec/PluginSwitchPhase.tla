\* GENERATED from plugin_switch_phase.inc -- DO NOT EDIT
\* Extend PluginSwitchPhase in a separate module for business properties.
---- MODULE PluginSwitchPhase ----

VARIABLES state, event

States == {"Open", "Fenced", "Ready"}
Events == {"Prepare", "Idle", "Reject", "Commit"}
AllowedTerminals == {}

Init == state = "Open" /\ event = "NONE"

Next ==
  \/ /\ state = "Open" /\ state' = "Fenced" /\ event' = "Prepare"
  \/ /\ state = "Fenced" /\ state' = "Ready" /\ event' = "Idle"
  \/ /\ state = "Fenced" /\ state' = "Open" /\ event' = "Reject"
  \/ /\ state = "Ready" /\ state' = "Open" /\ event' = "Reject"
  \/ /\ state = "Ready" /\ state' = "Open" /\ event' = "Commit"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
