\* GENERATED from recovery_transaction_phase.inc -- DO NOT EDIT
\* Extend ModelRecoveryTransactionPhase in a separate module for business properties.
---- MODULE ModelRecoveryTransactionPhase ----

VARIABLES state, event

States == {"Inspecting", "SanitizingOnly", "ProbingEscalation", "AwaitingEscalation", "Sanitizing", "ProbingContinuation", "AwaitingContinuation", "Merging", "Completed", "Aborted"}
Events == {"KeepOriginal", "Disabled", "OfferEscalation", "KeepFragment", "AdmitEscalation", "RefuseEscalation", "OfferContinuation", "AdmitContinuation", "RefuseContinuation", "Truncated", "Final", "Exhausted", "SanitizedOnly", "Merged", "Abort"}
AllowedTerminals == {"Completed", "Aborted"}

Init == state = "Inspecting" /\ event = "NONE"

Next ==
  \/ /\ state = "Inspecting" /\ state' = "Completed" /\ event' = "KeepOriginal"
  \/ /\ state = "Inspecting" /\ state' = "SanitizingOnly" /\ event' = "Disabled"
  \/ /\ state = "Inspecting" /\ state' = "ProbingEscalation" /\ event' = "OfferEscalation"
  \/ /\ state = "Inspecting" /\ state' = "Sanitizing" /\ event' = "KeepFragment"
  \/ /\ state = "Inspecting" /\ state' = "Aborted" /\ event' = "Abort"
  \/ /\ state = "SanitizingOnly" /\ state' = "Completed" /\ event' = "SanitizedOnly"
  \/ /\ state = "SanitizingOnly" /\ state' = "Aborted" /\ event' = "Abort"
  \/ /\ state = "ProbingEscalation" /\ state' = "AwaitingEscalation" /\ event' = "AdmitEscalation"
  \/ /\ state = "ProbingEscalation" /\ state' = "Sanitizing" /\ event' = "RefuseEscalation"
  \/ /\ state = "ProbingEscalation" /\ state' = "Aborted" /\ event' = "Abort"
  \/ /\ state = "AwaitingEscalation" /\ state' = "Sanitizing" /\ event' = "Truncated"
  \/ /\ state = "AwaitingEscalation" /\ state' = "Merging" /\ event' = "Final"
  \/ /\ state = "AwaitingEscalation" /\ state' = "Aborted" /\ event' = "Abort"
  \/ /\ state = "Sanitizing" /\ state' = "ProbingContinuation" /\ event' = "OfferContinuation"
  \/ /\ state = "Sanitizing" /\ state' = "Merging" /\ event' = "Exhausted"
  \/ /\ state = "Sanitizing" /\ state' = "Aborted" /\ event' = "Abort"
  \/ /\ state = "ProbingContinuation" /\ state' = "AwaitingContinuation" /\ event' = "AdmitContinuation"
  \/ /\ state = "ProbingContinuation" /\ state' = "Merging" /\ event' = "RefuseContinuation"
  \/ /\ state = "ProbingContinuation" /\ state' = "Aborted" /\ event' = "Abort"
  \/ /\ state = "AwaitingContinuation" /\ state' = "Sanitizing" /\ event' = "Truncated"
  \/ /\ state = "AwaitingContinuation" /\ state' = "Merging" /\ event' = "Final"
  \/ /\ state = "AwaitingContinuation" /\ state' = "Aborted" /\ event' = "Abort"
  \/ /\ state = "Merging" /\ state' = "Completed" /\ event' = "Merged"
  \/ /\ state = "Merging" /\ state' = "Aborted" /\ event' = "Abort"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
