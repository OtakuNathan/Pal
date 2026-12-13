\* GENERATED from plugin_retirement_phase.inc -- DO NOT EDIT
\* Extend PluginRetirementPhase in a separate module for business properties.
---- MODULE PluginRetirementPhase ----

VARIABLES state, event

States == {"Start", "Preflight", "Withdraw", "Resume", "Commit", "MarkDetached", "Cleanup", "RetainFailure", "PublishAttachedError", "PublishCleanupFailed", "Finalize", "Done"}
Events == {"Check", "Withdraw", "Resume", "Commit", "MarkDetached", "Cleanup", "Retain", "AttachedError", "CleanupFailed", "Finalize", "Finish"}
AllowedTerminals == {"Done"}

Init == state = "Start" /\ event = "NONE"

Next ==
  \/ /\ state = "Start" /\ state' = "Preflight" /\ event' = "Check"
  \/ /\ state = "Start" /\ state' = "Cleanup" /\ event' = "Cleanup"
  \/ /\ state = "Start" /\ state' = "MarkDetached" /\ event' = "MarkDetached"
  \/ /\ state = "Start" /\ state' = "Done" /\ event' = "Finish"
  \/ /\ state = "Preflight" /\ state' = "Withdraw" /\ event' = "Withdraw"
  \/ /\ state = "Preflight" /\ state' = "Resume" /\ event' = "Resume"
  \/ /\ state = "Withdraw" /\ state' = "Commit" /\ event' = "Commit"
  \/ /\ state = "Withdraw" /\ state' = "Resume" /\ event' = "Resume"
  \/ /\ state = "Resume" /\ state' = "PublishAttachedError" /\ event' = "AttachedError"
  \/ /\ state = "Resume" /\ state' = "Done" /\ event' = "Finish"
  \/ /\ state = "Commit" /\ state' = "MarkDetached" /\ event' = "MarkDetached"
  \/ /\ state = "Commit" /\ state' = "Done" /\ event' = "Finish"
  \/ /\ state = "MarkDetached" /\ state' = "Cleanup" /\ event' = "Cleanup"
  \/ /\ state = "MarkDetached" /\ state' = "Done" /\ event' = "Finish"
  \/ /\ state = "Cleanup" /\ state' = "RetainFailure" /\ event' = "Retain"
  \/ /\ state = "Cleanup" /\ state' = "PublishCleanupFailed" /\ event' = "CleanupFailed"
  \/ /\ state = "Cleanup" /\ state' = "Finalize" /\ event' = "Finalize"
  \/ /\ state = "Cleanup" /\ state' = "Done" /\ event' = "Finish"
  \/ /\ state = "RetainFailure" /\ state' = "PublishCleanupFailed" /\ event' = "CleanupFailed"
  \/ /\ state = "RetainFailure" /\ state' = "Done" /\ event' = "Finish"
  \/ /\ state = "Finalize" /\ state' = "PublishCleanupFailed" /\ event' = "CleanupFailed"
  \/ /\ state = "Finalize" /\ state' = "Done" /\ event' = "Finish"
  \/ /\ state = "PublishAttachedError" /\ state' = "Done" /\ event' = "Finish"
  \/ /\ state = "PublishCleanupFailed" /\ state' = "Done" /\ event' = "Finish"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
