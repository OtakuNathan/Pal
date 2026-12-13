\* GENERATED from memory_swap_phase.inc -- DO NOT EDIT
\* Extend MemorySwapPhase in a separate module for business properties.
---- MODULE MemorySwapPhase ----

VARIABLES state, event

States == {"Preparing", "Copying", "CatchingUp", "Ready", "Committed", "Indexing", "Complete", "Superseded"}
Events == {"Snapshot", "Copied", "Verified", "Commit", "Retry", "Recover", "Index", "Indexed", "Supersede", "Abandon"}
AllowedTerminals == {"Complete", "Superseded"}

Init == state = "Preparing" /\ event = "NONE"

Next ==
  \/ /\ state = "Preparing" /\ state' = "Copying" /\ event' = "Snapshot"
  \/ /\ state = "Copying" /\ state' = "CatchingUp" /\ event' = "Copied"
  \/ /\ state = "CatchingUp" /\ state' = "Ready" /\ event' = "Verified"
  \/ /\ state = "Ready" /\ state' = "Committed" /\ event' = "Commit"
  \/ /\ state = "Preparing" /\ state' = "Preparing" /\ event' = "Retry"
  \/ /\ state = "Copying" /\ state' = "Preparing" /\ event' = "Retry"
  \/ /\ state = "CatchingUp" /\ state' = "Preparing" /\ event' = "Retry"
  \/ /\ state = "Ready" /\ state' = "Preparing" /\ event' = "Retry"
  \/ /\ state = "Preparing" /\ state' = "Committed" /\ event' = "Recover"
  \/ /\ state = "Copying" /\ state' = "Committed" /\ event' = "Recover"
  \/ /\ state = "CatchingUp" /\ state' = "Committed" /\ event' = "Recover"
  \/ /\ state = "Ready" /\ state' = "Committed" /\ event' = "Recover"
  \/ /\ state = "Committed" /\ state' = "Indexing" /\ event' = "Index"
  \/ /\ state = "Indexing" /\ state' = "Complete" /\ event' = "Indexed"
  \/ /\ state = "Preparing" /\ state' = "Superseded" /\ event' = "Supersede"
  \/ /\ state = "Copying" /\ state' = "Superseded" /\ event' = "Supersede"
  \/ /\ state = "CatchingUp" /\ state' = "Superseded" /\ event' = "Supersede"
  \/ /\ state = "Ready" /\ state' = "Superseded" /\ event' = "Supersede"
  \/ /\ state = "Committed" /\ state' = "Superseded" /\ event' = "Supersede"
  \/ /\ state = "Indexing" /\ state' = "Superseded" /\ event' = "Supersede"
  \/ /\ state = "Preparing" /\ state' = "Superseded" /\ event' = "Abandon"
  \/ /\ state = "Copying" /\ state' = "Superseded" /\ event' = "Abandon"
  \/ /\ state = "CatchingUp" /\ state' = "Superseded" /\ event' = "Abandon"
  \/ /\ state = "Ready" /\ state' = "Superseded" /\ event' = "Abandon"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
