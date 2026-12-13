\* GENERATED from plugin_scope_rollback_phase.inc -- DO NOT EDIT
\* Extend PluginScopeRollbackPhase in a separate module for business properties.
---- MODULE PluginScopeRollbackPhase ----

VARIABLES state, event

States == {"Start", "Prepare", "BeginRetirement", "Revoke", "Unmount", "WithdrawSurface", "Unregister", "MarkWithdrawn", "CloseStack", "DropImport", "InspectRegistration", "CloseRegistration", "Done"}
Events == {"Prepare", "BeginRetirement", "Revoke", "Unmount", "WithdrawSurface", "Unregister", "MarkWithdrawn", "CloseStack", "DropImport", "InspectRegistration", "CloseRegistration", "Finish"}
AllowedTerminals == {"Done"}

Init == state = "Start" /\ event = "NONE"

Next ==
  \/ /\ state = "Start" /\ state' = "Prepare" /\ event' = "Prepare"
  \/ /\ state = "Start" /\ state' = "BeginRetirement" /\ event' = "BeginRetirement"
  \/ /\ state = "Start" /\ state' = "DropImport" /\ event' = "DropImport"
  \/ /\ state = "Prepare" /\ state' = "BeginRetirement" /\ event' = "BeginRetirement"
  \/ /\ state = "BeginRetirement" /\ state' = "Revoke" /\ event' = "Revoke"
  \/ /\ state = "BeginRetirement" /\ state' = "CloseStack" /\ event' = "CloseStack"
  \/ /\ state = "Revoke" /\ state' = "Unmount" /\ event' = "Unmount"
  \/ /\ state = "Unmount" /\ state' = "WithdrawSurface" /\ event' = "WithdrawSurface"
  \/ /\ state = "WithdrawSurface" /\ state' = "Unregister" /\ event' = "Unregister"
  \/ /\ state = "Unregister" /\ state' = "MarkWithdrawn" /\ event' = "MarkWithdrawn"
  \/ /\ state = "MarkWithdrawn" /\ state' = "CloseStack" /\ event' = "CloseStack"
  \/ /\ state = "CloseStack" /\ state' = "DropImport" /\ event' = "DropImport"
  \/ /\ state = "DropImport" /\ state' = "InspectRegistration" /\ event' = "InspectRegistration"
  \/ /\ state = "InspectRegistration" /\ state' = "CloseRegistration" /\ event' = "CloseRegistration"
  \/ /\ state = "Prepare" /\ state' = "Done" /\ event' = "Finish"
  \/ /\ state = "BeginRetirement" /\ state' = "Done" /\ event' = "Finish"
  \/ /\ state = "Revoke" /\ state' = "Done" /\ event' = "Finish"
  \/ /\ state = "Unmount" /\ state' = "Done" /\ event' = "Finish"
  \/ /\ state = "WithdrawSurface" /\ state' = "Done" /\ event' = "Finish"
  \/ /\ state = "Unregister" /\ state' = "Done" /\ event' = "Finish"
  \/ /\ state = "MarkWithdrawn" /\ state' = "Done" /\ event' = "Finish"
  \/ /\ state = "CloseStack" /\ state' = "Done" /\ event' = "Finish"
  \/ /\ state = "DropImport" /\ state' = "Done" /\ event' = "Finish"
  \/ /\ state = "InspectRegistration" /\ state' = "Done" /\ event' = "Finish"
  \/ /\ state = "CloseRegistration" /\ state' = "Done" /\ event' = "Finish"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
