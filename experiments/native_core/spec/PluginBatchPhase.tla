\* GENERATED from plugin_batch_phase.inc -- DO NOT EDIT
\* Extend PluginBatchPhase in a separate module for business properties.
---- MODULE PluginBatchPhase ----

VARIABLES state, event

States == {"Start", "Probe", "Attach", "Suspend", "Detach", "VerifyEmpty", "Done"}
Events == {"Probe", "Attach", "Suspend", "Detach", "Verify", "Finish", "Abort"}
AllowedTerminals == {"Done"}

Init == state = "Start" /\ event = "NONE"

Next ==
  \/ /\ state = "Start" /\ state' = "Probe" /\ event' = "Probe"
  \/ /\ state = "Start" /\ state' = "Suspend" /\ event' = "Suspend"
  \/ /\ state = "Start" /\ state' = "Detach" /\ event' = "Detach"
  \/ /\ state = "Start" /\ state' = "VerifyEmpty" /\ event' = "Verify"
  \/ /\ state = "Start" /\ state' = "Done" /\ event' = "Finish"
  \/ /\ state = "Probe" /\ state' = "Probe" /\ event' = "Probe"
  \/ /\ state = "Probe" /\ state' = "Attach" /\ event' = "Attach"
  \/ /\ state = "Probe" /\ state' = "Done" /\ event' = "Finish"
  \/ /\ state = "Attach" /\ state' = "Probe" /\ event' = "Probe"
  \/ /\ state = "Attach" /\ state' = "Done" /\ event' = "Finish"
  \/ /\ state = "Suspend" /\ state' = "Detach" /\ event' = "Detach"
  \/ /\ state = "Detach" /\ state' = "Suspend" /\ event' = "Suspend"
  \/ /\ state = "Detach" /\ state' = "Detach" /\ event' = "Detach"
  \/ /\ state = "Detach" /\ state' = "VerifyEmpty" /\ event' = "Verify"
  \/ /\ state = "Detach" /\ state' = "Done" /\ event' = "Finish"
  \/ /\ state = "VerifyEmpty" /\ state' = "Done" /\ event' = "Finish"
  \/ /\ state = "Start" /\ state' = "Done" /\ event' = "Abort"
  \/ /\ state = "Probe" /\ state' = "Done" /\ event' = "Abort"
  \/ /\ state = "Attach" /\ state' = "Done" /\ event' = "Abort"
  \/ /\ state = "Suspend" /\ state' = "Done" /\ event' = "Abort"
  \/ /\ state = "Detach" /\ state' = "Done" /\ event' = "Abort"
  \/ /\ state = "VerifyEmpty" /\ state' = "Done" /\ event' = "Abort"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
