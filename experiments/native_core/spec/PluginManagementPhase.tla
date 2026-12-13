\* GENERATED from plugin_management_phase.inc -- DO NOT EDIT
\* Extend PluginManagementPhase in a separate module for business properties.
---- MODULE PluginManagementPhase ----

VARIABLES state, event

States == {"Start", "Detach", "ProbeGeneration", "StageEnable", "Attach", "RestoreEnable", "CommitEnable", "DisableWrite", "Done"}
Events == {"Detach", "Probe", "Stage", "Attach", "Restore", "Commit", "Disable", "Finish", "Abort"}
AllowedTerminals == {"Done"}

Init == state = "Start" /\ event = "NONE"

Next ==
  \/ /\ state = "Start" /\ state' = "Detach" /\ event' = "Detach"
  \/ /\ state = "Start" /\ state' = "StageEnable" /\ event' = "Stage"
  \/ /\ state = "Start" /\ state' = "Attach" /\ event' = "Attach"
  \/ /\ state = "Start" /\ state' = "DisableWrite" /\ event' = "Disable"
  \/ /\ state = "Start" /\ state' = "Done" /\ event' = "Finish"
  \/ /\ state = "Detach" /\ state' = "ProbeGeneration" /\ event' = "Probe"
  \/ /\ state = "Detach" /\ state' = "Attach" /\ event' = "Attach"
  \/ /\ state = "Detach" /\ state' = "DisableWrite" /\ event' = "Disable"
  \/ /\ state = "Detach" /\ state' = "Done" /\ event' = "Finish"
  \/ /\ state = "ProbeGeneration" /\ state' = "Detach" /\ event' = "Detach"
  \/ /\ state = "ProbeGeneration" /\ state' = "Attach" /\ event' = "Attach"
  \/ /\ state = "StageEnable" /\ state' = "Attach" /\ event' = "Attach"
  \/ /\ state = "StageEnable" /\ state' = "CommitEnable" /\ event' = "Commit"
  \/ /\ state = "StageEnable" /\ state' = "Done" /\ event' = "Finish"
  \/ /\ state = "Attach" /\ state' = "RestoreEnable" /\ event' = "Restore"
  \/ /\ state = "Attach" /\ state' = "CommitEnable" /\ event' = "Commit"
  \/ /\ state = "Attach" /\ state' = "Done" /\ event' = "Finish"
  \/ /\ state = "RestoreEnable" /\ state' = "Done" /\ event' = "Finish"
  \/ /\ state = "CommitEnable" /\ state' = "Done" /\ event' = "Finish"
  \/ /\ state = "DisableWrite" /\ state' = "Done" /\ event' = "Finish"
  \/ /\ state = "Start" /\ state' = "Done" /\ event' = "Abort"
  \/ /\ state = "Detach" /\ state' = "Done" /\ event' = "Abort"
  \/ /\ state = "ProbeGeneration" /\ state' = "Done" /\ event' = "Abort"
  \/ /\ state = "StageEnable" /\ state' = "Done" /\ event' = "Abort"
  \/ /\ state = "Attach" /\ state' = "Done" /\ event' = "Abort"
  \/ /\ state = "RestoreEnable" /\ state' = "Done" /\ event' = "Abort"
  \/ /\ state = "CommitEnable" /\ state' = "Done" /\ event' = "Abort"
  \/ /\ state = "DisableWrite" /\ state' = "Done" /\ event' = "Abort"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
