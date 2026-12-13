\* GENERATED from memory_swap_generation_background_phase.inc -- DO NOT EDIT
\* Extend MemorySwapGenerationBackgroundPhase in a separate module for business properties.
---- MODULE MemorySwapGenerationBackgroundPhase ----

VARIABLES state, event

States == {"Idle", "Admitting", "Copying", "Notice", "Waiting", "Claiming", "Reviewing", "InspectingNotice", "DeliveringNotice", "Finalizing", "Releasing", "Pausing", "Aborting"}
Events == {"Begin", "ScheduleReview", "Review", "Reviewed", "Admitted", "Copied", "Notified", "Claim", "Retry", "Claimed", "DeliverNotice", "NoticeJoined", "Join", "Pause", "Abort", "Done"}
AllowedTerminals == {}

Init == state = "Idle" /\ event = "NONE"

Next ==
  \/ /\ state = "Idle" /\ state' = "Admitting" /\ event' = "Begin"
  \/ /\ state = "Idle" /\ state' = "Waiting" /\ event' = "ScheduleReview"
  \/ /\ state = "Claiming" /\ state' = "Reviewing" /\ event' = "Review"
  \/ /\ state = "Reviewing" /\ state' = "Finalizing" /\ event' = "Reviewed"
  \/ /\ state = "Reviewing" /\ state' = "Releasing" /\ event' = "Join"
  \/ /\ state = "Admitting" /\ state' = "Notice" /\ event' = "Admitted"
  \/ /\ state = "Admitting" /\ state' = "Aborting" /\ event' = "Abort"
  \/ /\ state = "Admitting" /\ state' = "Idle" /\ event' = "Done"
  \/ /\ state = "Notice" /\ state' = "Copying" /\ event' = "Notified"
  \/ /\ state = "Notice" /\ state' = "Aborting" /\ event' = "Abort"
  \/ /\ state = "Notice" /\ state' = "Idle" /\ event' = "Done"
  \/ /\ state = "Notice" /\ state' = "Pausing" /\ event' = "Pause"
  \/ /\ state = "Copying" /\ state' = "Waiting" /\ event' = "Copied"
  \/ /\ state = "Copying" /\ state' = "Pausing" /\ event' = "Pause"
  \/ /\ state = "Copying" /\ state' = "Aborting" /\ event' = "Abort"
  \/ /\ state = "Copying" /\ state' = "Idle" /\ event' = "Done"
  \/ /\ state = "Waiting" /\ state' = "Aborting" /\ event' = "Abort"
  \/ /\ state = "Waiting" /\ state' = "Claiming" /\ event' = "Claim"
  \/ /\ state = "Waiting" /\ state' = "Pausing" /\ event' = "Pause"
  \/ /\ state = "Waiting" /\ state' = "Idle" /\ event' = "Done"
  \/ /\ state = "Claiming" /\ state' = "Waiting" /\ event' = "Retry"
  \/ /\ state = "Claiming" /\ state' = "InspectingNotice" /\ event' = "Claimed"
  \/ /\ state = "InspectingNotice" /\ state' = "DeliveringNotice" /\ event' = "DeliverNotice"
  \/ /\ state = "InspectingNotice" /\ state' = "Finalizing" /\ event' = "NoticeJoined"
  \/ /\ state = "InspectingNotice" /\ state' = "Releasing" /\ event' = "Join"
  \/ /\ state = "DeliveringNotice" /\ state' = "Finalizing" /\ event' = "NoticeJoined"
  \/ /\ state = "DeliveringNotice" /\ state' = "Releasing" /\ event' = "Join"
  \/ /\ state = "Claiming" /\ state' = "Releasing" /\ event' = "Join"
  \/ /\ state = "Finalizing" /\ state' = "Releasing" /\ event' = "Join"
  \/ /\ state = "Releasing" /\ state' = "Aborting" /\ event' = "Abort"
  \/ /\ state = "Releasing" /\ state' = "Pausing" /\ event' = "Pause"
  \/ /\ state = "Releasing" /\ state' = "Idle" /\ event' = "Done"
  \/ /\ state = "Pausing" /\ state' = "Idle" /\ event' = "Done"
  \/ /\ state = "Aborting" /\ state' = "Idle" /\ event' = "Done"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
