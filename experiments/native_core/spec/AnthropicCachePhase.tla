\* GENERATED from anthropic_cache_phase.inc -- DO NOT EDIT
\* Extend AnthropicCachePhase in a separate module for business properties.
---- MODULE AnthropicCachePhase ----

VARIABLES state, event

States == {"Idle", "Prepared", "Submitted", "Joined", "Settled", "Retired"}
Events == {"Prepare", "Admit", "Join", "Succeed", "Fail", "Retire"}
AllowedTerminals == {"Retired"}

Init == state = "Idle" /\ event = "NONE"

Next ==
  \/ /\ state = "Idle" /\ state' = "Prepared" /\ event' = "Prepare"
  \/ /\ state = "Prepared" /\ state' = "Prepared" /\ event' = "Prepare"
  \/ /\ state = "Submitted" /\ state' = "Prepared" /\ event' = "Prepare"
  \/ /\ state = "Joined" /\ state' = "Prepared" /\ event' = "Prepare"
  \/ /\ state = "Settled" /\ state' = "Prepared" /\ event' = "Prepare"
  \/ /\ state = "Prepared" /\ state' = "Submitted" /\ event' = "Admit"
  \/ /\ state = "Submitted" /\ state' = "Joined" /\ event' = "Join"
  \/ /\ state = "Joined" /\ state' = "Settled" /\ event' = "Succeed"
  \/ /\ state = "Prepared" /\ state' = "Settled" /\ event' = "Fail"
  \/ /\ state = "Submitted" /\ state' = "Settled" /\ event' = "Fail"
  \/ /\ state = "Joined" /\ state' = "Settled" /\ event' = "Fail"
  \/ /\ state = "Idle" /\ state' = "Retired" /\ event' = "Retire"
  \/ /\ state = "Prepared" /\ state' = "Retired" /\ event' = "Retire"
  \/ /\ state = "Submitted" /\ state' = "Retired" /\ event' = "Retire"
  \/ /\ state = "Joined" /\ state' = "Retired" /\ event' = "Retire"
  \/ /\ state = "Settled" /\ state' = "Retired" /\ event' = "Retire"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
