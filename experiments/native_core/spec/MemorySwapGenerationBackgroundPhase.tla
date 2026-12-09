\* GENERATED from memory_swap_generation_background_phase.inc -- DO NOT EDIT
\* Extend MemorySwapGenerationBackgroundPhase in a separate module for business properties.
---- MODULE MemorySwapGenerationBackgroundPhase ----

VARIABLES state, event

States == {"Idle", "Copying", "Notice", "Waiting", "Claiming", "Finalizing", "Releasing", "Pausing"}
Events == {"Begin", "Copied", "Notified", "Claim", "Retry", "Claimed", "Join", "Pause", "Done"}
AllowedTerminals == {}

Init == state = "Idle" /\ event = "NONE"

Next ==
  \/ /\ state = "Idle" /\ state' = "Copying" /\ event' = "Begin"
  \/ /\ state = "Copying" /\ state' = "Notice" /\ event' = "Copied"
  \/ /\ state = "Copying" /\ state' = "Idle" /\ event' = "Done"
  \/ /\ state = "Notice" /\ state' = "Waiting" /\ event' = "Notified"
  \/ /\ state = "Notice" /\ state' = "Idle" /\ event' = "Done"
  \/ /\ state = "Notice" /\ state' = "Pausing" /\ event' = "Pause"
  \/ /\ state = "Waiting" /\ state' = "Claiming" /\ event' = "Claim"
  \/ /\ state = "Waiting" /\ state' = "Pausing" /\ event' = "Pause"
  \/ /\ state = "Waiting" /\ state' = "Idle" /\ event' = "Done"
  \/ /\ state = "Claiming" /\ state' = "Waiting" /\ event' = "Retry"
  \/ /\ state = "Claiming" /\ state' = "Finalizing" /\ event' = "Claimed"
  \/ /\ state = "Claiming" /\ state' = "Releasing" /\ event' = "Join"
  \/ /\ state = "Finalizing" /\ state' = "Releasing" /\ event' = "Join"
  \/ /\ state = "Releasing" /\ state' = "Pausing" /\ event' = "Pause"
  \/ /\ state = "Releasing" /\ state' = "Idle" /\ event' = "Done"
  \/ /\ state = "Pausing" /\ state' = "Idle" /\ event' = "Done"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
