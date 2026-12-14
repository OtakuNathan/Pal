\* GENERATED from module_publication_phase.inc -- DO NOT EDIT
\* Extend ModulePublicationPhase in a separate module for business properties.
---- MODULE ModulePublicationPhase ----

VARIABLES state, event

States == {"Idle", "Checking", "RetryAwait", "ApplyAwait", "CleanupAwait"}
Events == {"Start", "OfferRetry", "OfferApply", "Finish", "RetryOK", "RetryFailed", "ApplyOK", "ApplyFailed", "ApplyNeedsCleanup", "CleanupSettled"}
AllowedTerminals == {}

Init == state = "Idle" /\ event = "NONE"

Next ==
  \/ /\ state = "Idle" /\ state' = "Checking" /\ event' = "Start"
  \/ /\ state = "Checking" /\ state' = "RetryAwait" /\ event' = "OfferRetry"
  \/ /\ state = "Checking" /\ state' = "ApplyAwait" /\ event' = "OfferApply"
  \/ /\ state = "Checking" /\ state' = "Idle" /\ event' = "Finish"
  \/ /\ state = "RetryAwait" /\ state' = "Checking" /\ event' = "RetryOK"
  \/ /\ state = "RetryAwait" /\ state' = "Idle" /\ event' = "RetryFailed"
  \/ /\ state = "ApplyAwait" /\ state' = "Idle" /\ event' = "ApplyOK"
  \/ /\ state = "ApplyAwait" /\ state' = "Idle" /\ event' = "ApplyFailed"
  \/ /\ state = "ApplyAwait" /\ state' = "CleanupAwait" /\ event' = "ApplyNeedsCleanup"
  \/ /\ state = "CleanupAwait" /\ state' = "Idle" /\ event' = "CleanupSettled"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
