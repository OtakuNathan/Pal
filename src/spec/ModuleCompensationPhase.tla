\* GENERATED from module_compensation_phase.inc -- DO NOT EDIT
\* Extend ModuleCompensationPhase in a separate module for business properties.
---- MODULE ModuleCompensationPhase ----

VARIABLES state, event

States == {"Withdraw", "Restore", "Done"}
Events == {"WithdrawContinue", "WithdrawDone", "RestoreDone", "DiscardRestoration"}
AllowedTerminals == {"Done"}

Init == state = "Withdraw" /\ event = "NONE"

Next ==
  \/ /\ state = "Withdraw" /\ state' = "Restore" /\ event' = "WithdrawContinue"
  \/ /\ state = "Withdraw" /\ state' = "Done" /\ event' = "WithdrawDone"
  \/ /\ state = "Restore" /\ state' = "Done" /\ event' = "RestoreDone"
  \/ /\ state = "Withdraw" /\ state' = "Withdraw" /\ event' = "DiscardRestoration"
  \/ /\ state = "Restore" /\ state' = "Withdraw" /\ event' = "DiscardRestoration"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
