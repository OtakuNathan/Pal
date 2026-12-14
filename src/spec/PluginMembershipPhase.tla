\* GENERATED from plugin_membership_phase.inc -- DO NOT EDIT
\* Extend PluginMembershipPhase in a separate module for business properties.
---- MODULE PluginMembershipPhase ----

VARIABLES state, event

States == {"Vacant", "Generation", "Rollback"}
Events == {"ClaimGeneration", "ClaimRollback", "ReleaseGeneration", "ReleaseRollback"}
AllowedTerminals == {}

Init == state = "Vacant" /\ event = "NONE"

Next ==
  \/ /\ state = "Vacant" /\ state' = "Generation" /\ event' = "ClaimGeneration"
  \/ /\ state = "Vacant" /\ state' = "Rollback" /\ event' = "ClaimRollback"
  \/ /\ state = "Generation" /\ state' = "Vacant" /\ event' = "ReleaseGeneration"
  \/ /\ state = "Rollback" /\ state' = "Vacant" /\ event' = "ReleaseRollback"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
