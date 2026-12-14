\* GENERATED from plugin_publication_phase.inc -- DO NOT EDIT
\* Extend PluginPublicationPhase in a separate module for business properties.
---- MODULE PluginPublicationPhase ----

VARIABLES state, event

States == {"Start", "Load", "CreateScope", "StartPlugin", "Register", "Claim", "InstallChannel", "InstallExecution", "MarkPublish", "ProviderRefs", "PromptFragments", "EventSources", "EventHandlers", "ModuleCapabilities", "ControlHandlers", "DeferControl", "BindGeneration", "BindHandles", "PublishModule", "Observer", "Subscriptions", "SetAttached", "Commit", "Rollback", "RetainRollback", "RetainGeneration", "ReleaseGeneration", "PublishFailure", "Done"}
Events == {"Load", "CreateScope", "StartPlugin", "Register", "Claim", "InstallChannel", "InstallExecution", "MarkPublish", "ProviderRefs", "PromptFragments", "EventSources", "EventHandlers", "ModuleCapabilities", "ControlHandlers", "DeferControl", "BindGeneration", "BindHandles", "PublishModule", "Observer", "Subscriptions", "SetAttached", "Commit", "Rollback", "RetainRollback", "RetainGeneration", "ReleaseGeneration", "PublishFailure", "Finish"}
AllowedTerminals == {"Done"}

Init == state = "Start" /\ event = "NONE"

Next ==
  \/ /\ state = "Start" /\ state' = "Load" /\ event' = "Load"
  \/ /\ state = "Start" /\ state' = "PublishFailure" /\ event' = "PublishFailure"
  \/ /\ state = "Start" /\ state' = "Done" /\ event' = "Finish"
  \/ /\ state = "Load" /\ state' = "CreateScope" /\ event' = "CreateScope"
  \/ /\ state = "Load" /\ state' = "Rollback" /\ event' = "Rollback"
  \/ /\ state = "CreateScope" /\ state' = "StartPlugin" /\ event' = "StartPlugin"
  \/ /\ state = "CreateScope" /\ state' = "Rollback" /\ event' = "Rollback"
  \/ /\ state = "StartPlugin" /\ state' = "Register" /\ event' = "Register"
  \/ /\ state = "StartPlugin" /\ state' = "Rollback" /\ event' = "Rollback"
  \/ /\ state = "Register" /\ state' = "Claim" /\ event' = "Claim"
  \/ /\ state = "Register" /\ state' = "Rollback" /\ event' = "Rollback"
  \/ /\ state = "Claim" /\ state' = "InstallChannel" /\ event' = "InstallChannel"
  \/ /\ state = "Claim" /\ state' = "Rollback" /\ event' = "Rollback"
  \/ /\ state = "InstallChannel" /\ state' = "InstallExecution" /\ event' = "InstallExecution"
  \/ /\ state = "InstallChannel" /\ state' = "Rollback" /\ event' = "Rollback"
  \/ /\ state = "InstallExecution" /\ state' = "MarkPublish" /\ event' = "MarkPublish"
  \/ /\ state = "InstallExecution" /\ state' = "Rollback" /\ event' = "Rollback"
  \/ /\ state = "MarkPublish" /\ state' = "ProviderRefs" /\ event' = "ProviderRefs"
  \/ /\ state = "MarkPublish" /\ state' = "Rollback" /\ event' = "Rollback"
  \/ /\ state = "ProviderRefs" /\ state' = "PromptFragments" /\ event' = "PromptFragments"
  \/ /\ state = "ProviderRefs" /\ state' = "Rollback" /\ event' = "Rollback"
  \/ /\ state = "PromptFragments" /\ state' = "EventSources" /\ event' = "EventSources"
  \/ /\ state = "PromptFragments" /\ state' = "Rollback" /\ event' = "Rollback"
  \/ /\ state = "EventSources" /\ state' = "EventHandlers" /\ event' = "EventHandlers"
  \/ /\ state = "EventSources" /\ state' = "Rollback" /\ event' = "Rollback"
  \/ /\ state = "EventHandlers" /\ state' = "ModuleCapabilities" /\ event' = "ModuleCapabilities"
  \/ /\ state = "EventHandlers" /\ state' = "Rollback" /\ event' = "Rollback"
  \/ /\ state = "ModuleCapabilities" /\ state' = "ControlHandlers" /\ event' = "ControlHandlers"
  \/ /\ state = "ModuleCapabilities" /\ state' = "Rollback" /\ event' = "Rollback"
  \/ /\ state = "ControlHandlers" /\ state' = "DeferControl" /\ event' = "DeferControl"
  \/ /\ state = "ControlHandlers" /\ state' = "Rollback" /\ event' = "Rollback"
  \/ /\ state = "DeferControl" /\ state' = "BindGeneration" /\ event' = "BindGeneration"
  \/ /\ state = "DeferControl" /\ state' = "Rollback" /\ event' = "Rollback"
  \/ /\ state = "BindGeneration" /\ state' = "BindHandles" /\ event' = "BindHandles"
  \/ /\ state = "BindGeneration" /\ state' = "Rollback" /\ event' = "Rollback"
  \/ /\ state = "BindHandles" /\ state' = "PublishModule" /\ event' = "PublishModule"
  \/ /\ state = "BindHandles" /\ state' = "Rollback" /\ event' = "Rollback"
  \/ /\ state = "PublishModule" /\ state' = "Observer" /\ event' = "Observer"
  \/ /\ state = "PublishModule" /\ state' = "Rollback" /\ event' = "Rollback"
  \/ /\ state = "Observer" /\ state' = "Subscriptions" /\ event' = "Subscriptions"
  \/ /\ state = "Observer" /\ state' = "Rollback" /\ event' = "Rollback"
  \/ /\ state = "Subscriptions" /\ state' = "SetAttached" /\ event' = "SetAttached"
  \/ /\ state = "Subscriptions" /\ state' = "Rollback" /\ event' = "Rollback"
  \/ /\ state = "SetAttached" /\ state' = "Commit" /\ event' = "Commit"
  \/ /\ state = "SetAttached" /\ state' = "Rollback" /\ event' = "Rollback"
  \/ /\ state = "Commit" /\ state' = "Done" /\ event' = "Finish"
  \/ /\ state = "Commit" /\ state' = "Rollback" /\ event' = "Rollback"
  \/ /\ state = "Rollback" /\ state' = "Done" /\ event' = "Finish"
  \/ /\ state = "RetainRollback" /\ state' = "Done" /\ event' = "Finish"
  \/ /\ state = "RetainGeneration" /\ state' = "Done" /\ event' = "Finish"
  \/ /\ state = "ReleaseGeneration" /\ state' = "Done" /\ event' = "Finish"
  \/ /\ state = "PublishFailure" /\ state' = "Done" /\ event' = "Finish"
  \/ /\ state = "Rollback" /\ state' = "RetainRollback" /\ event' = "RetainRollback"
  \/ /\ state = "Rollback" /\ state' = "RetainGeneration" /\ event' = "RetainGeneration"
  \/ /\ state = "Rollback" /\ state' = "ReleaseGeneration" /\ event' = "ReleaseGeneration"
  \/ /\ state = "Rollback" /\ state' = "PublishFailure" /\ event' = "PublishFailure"
  \/ /\ state = "RetainRollback" /\ state' = "PublishFailure" /\ event' = "PublishFailure"
  \/ /\ state = "RetainGeneration" /\ state' = "PublishFailure" /\ event' = "PublishFailure"
  \/ /\ state = "ReleaseGeneration" /\ state' = "PublishFailure" /\ event' = "PublishFailure"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
