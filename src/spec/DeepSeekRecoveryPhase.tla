\* GENERATED from deepseek_recovery_phase.inc -- DO NOT EDIT
\* Extend DeepSeekRecoveryPhase in a separate module for business properties.
---- MODULE DeepSeekRecoveryPhase ----

VARIABLES state, event

States == {"Ordinary", "AwaitingInstruction", "Ready", "Sealed"}
Events == {"OrdinaryMessage", "RecoveryFragment", "Continuation", "Seal"}
AllowedTerminals == {"Sealed"}

Init == state = "Ordinary" /\ event = "NONE"

Next ==
  \/ /\ state = "Ordinary" /\ state' = "Ordinary" /\ event' = "OrdinaryMessage"
  \/ /\ state = "Ordinary" /\ state' = "Ordinary" /\ event' = "Continuation"
  \/ /\ state = "Ordinary" /\ state' = "AwaitingInstruction" /\ event' = "RecoveryFragment"
  \/ /\ state = "AwaitingInstruction" /\ state' = "Ready" /\ event' = "Continuation"
  \/ /\ state = "Ready" /\ state' = "AwaitingInstruction" /\ event' = "RecoveryFragment"
  \/ /\ state = "Ordinary" /\ state' = "Sealed" /\ event' = "Seal"
  \/ /\ state = "Ready" /\ state' = "Sealed" /\ event' = "Seal"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
