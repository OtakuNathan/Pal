\* GENERATED from plugin_attach_phase.inc -- DO NOT EDIT
\* Extend PluginAttachPhase in a separate module for business properties.
---- MODULE PluginAttachPhase ----

VARIABLES state, event

States == {"Start", "ProbeDependency", "AttachDependency", "Blockers", "AttachSelf", "RestoreList", "ProbeRestore", "ClearSuspension", "AttachRestore", "Done"}
Events == {"Dependency", "CheckBlockers", "AttachDependency", "AttachSelf", "ListRestore", "ProbeRestore", "Clear", "Restore", "Finish", "Abort"}
AllowedTerminals == {"Done"}

Init == state = "Start" /\ event = "NONE"

Next ==
  \/ /\ state = "Start" /\ state' = "ProbeDependency" /\ event' = "Dependency"
  \/ /\ state = "Start" /\ state' = "Blockers" /\ event' = "CheckBlockers"
  \/ /\ state = "ProbeDependency" /\ state' = "ProbeDependency" /\ event' = "Dependency"
  \/ /\ state = "ProbeDependency" /\ state' = "Blockers" /\ event' = "CheckBlockers"
  \/ /\ state = "ProbeDependency" /\ state' = "AttachDependency" /\ event' = "AttachDependency"
  \/ /\ state = "ProbeDependency" /\ state' = "Done" /\ event' = "Finish"
  \/ /\ state = "AttachDependency" /\ state' = "ProbeDependency" /\ event' = "Dependency"
  \/ /\ state = "AttachDependency" /\ state' = "Blockers" /\ event' = "CheckBlockers"
  \/ /\ state = "AttachDependency" /\ state' = "Done" /\ event' = "Finish"
  \/ /\ state = "Blockers" /\ state' = "AttachSelf" /\ event' = "AttachSelf"
  \/ /\ state = "Blockers" /\ state' = "Done" /\ event' = "Finish"
  \/ /\ state = "AttachSelf" /\ state' = "RestoreList" /\ event' = "ListRestore"
  \/ /\ state = "AttachSelf" /\ state' = "Done" /\ event' = "Finish"
  \/ /\ state = "RestoreList" /\ state' = "ProbeRestore" /\ event' = "ProbeRestore"
  \/ /\ state = "RestoreList" /\ state' = "Done" /\ event' = "Finish"
  \/ /\ state = "ProbeRestore" /\ state' = "ClearSuspension" /\ event' = "Clear"
  \/ /\ state = "ProbeRestore" /\ state' = "ProbeRestore" /\ event' = "ProbeRestore"
  \/ /\ state = "ProbeRestore" /\ state' = "Done" /\ event' = "Finish"
  \/ /\ state = "ClearSuspension" /\ state' = "AttachRestore" /\ event' = "Restore"
  \/ /\ state = "ClearSuspension" /\ state' = "ProbeRestore" /\ event' = "ProbeRestore"
  \/ /\ state = "ClearSuspension" /\ state' = "Done" /\ event' = "Finish"
  \/ /\ state = "AttachRestore" /\ state' = "ProbeRestore" /\ event' = "ProbeRestore"
  \/ /\ state = "AttachRestore" /\ state' = "Done" /\ event' = "Finish"
  \/ /\ state = "Start" /\ state' = "Done" /\ event' = "Abort"
  \/ /\ state = "ProbeDependency" /\ state' = "Done" /\ event' = "Abort"
  \/ /\ state = "AttachDependency" /\ state' = "Done" /\ event' = "Abort"
  \/ /\ state = "Blockers" /\ state' = "Done" /\ event' = "Abort"
  \/ /\ state = "AttachSelf" /\ state' = "Done" /\ event' = "Abort"
  \/ /\ state = "RestoreList" /\ state' = "Done" /\ event' = "Abort"
  \/ /\ state = "ProbeRestore" /\ state' = "Done" /\ event' = "Abort"
  \/ /\ state = "ClearSuspension" /\ state' = "Done" /\ event' = "Abort"
  \/ /\ state = "AttachRestore" /\ state' = "Done" /\ event' = "Abort"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
