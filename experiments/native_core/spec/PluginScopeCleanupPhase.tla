\* GENERATED from plugin_scope_cleanup_phase.inc -- DO NOT EDIT
\* Extend PluginScopeCleanupPhase in a separate module for business properties.
---- MODULE PluginScopeCleanupPhase ----

VARIABLES state, event

States == {"Ready", "Invoking", "Waiting", "Checking", "Done"}
Events == {"Invoke", "Poll", "Success", "Failure", "Pending"}
AllowedTerminals == {"Done"}

Init == state = "Ready" /\ event = "NONE"

Next ==
  \/ /\ state = "Ready" /\ state' = "Invoking" /\ event' = "Invoke"
  \/ /\ state = "Invoking" /\ state' = "Done" /\ event' = "Success"
  \/ /\ state = "Invoking" /\ state' = "Ready" /\ event' = "Failure"
  \/ /\ state = "Invoking" /\ state' = "Waiting" /\ event' = "Pending"
  \/ /\ state = "Waiting" /\ state' = "Checking" /\ event' = "Poll"
  \/ /\ state = "Checking" /\ state' = "Done" /\ event' = "Success"
  \/ /\ state = "Checking" /\ state' = "Ready" /\ event' = "Failure"
  \/ /\ state = "Checking" /\ state' = "Waiting" /\ event' = "Pending"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
