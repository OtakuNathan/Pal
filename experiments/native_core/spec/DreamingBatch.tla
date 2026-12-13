\* GENERATED from dreaming_batch.inc -- DO NOT EDIT
\* Extend DreamingBatch in a separate module for business properties.
---- MODULE DreamingBatch ----

VARIABLES state, event

States == {"Ready", "Probe", "Budget", "Merge", "Inspect", "ReviewBudget", "Review", "Commit", "Completed", "Failed"}
Events == {"Extend", "Measure", "Submit", "Oversized", "Correct", "Invalid", "Split", "Exhausted", "Parsed", "Unchanged", "Candidate", "Approved", "Rejected", "NextItem", "NextBatch", "Finish"}
AllowedTerminals == {"Completed", "Failed"}

Init == state = "Ready" /\ event = "NONE"

Next ==
  \/ /\ state = "Ready" /\ state' = "Probe" /\ event' = "Extend"
  \/ /\ state = "Ready" /\ state' = "Budget" /\ event' = "Measure"
  \/ /\ state = "Ready" /\ state' = "Completed" /\ event' = "Finish"
  \/ /\ state = "Probe" /\ state' = "Probe" /\ event' = "Extend"
  \/ /\ state = "Probe" /\ state' = "Budget" /\ event' = "Measure"
  \/ /\ state = "Budget" /\ state' = "Merge" /\ event' = "Submit"
  \/ /\ state = "Budget" /\ state' = "Commit" /\ event' = "Oversized"
  \/ /\ state = "Merge" /\ state' = "Merge" /\ event' = "Correct"
  \/ /\ state = "Merge" /\ state' = "Failed" /\ event' = "Invalid"
  \/ /\ state = "Merge" /\ state' = "Ready" /\ event' = "Split"
  \/ /\ state = "Merge" /\ state' = "Commit" /\ event' = "Exhausted"
  \/ /\ state = "Merge" /\ state' = "Inspect" /\ event' = "Parsed"
  \/ /\ state = "Inspect" /\ state' = "Commit" /\ event' = "Unchanged"
  \/ /\ state = "Inspect" /\ state' = "ReviewBudget" /\ event' = "Candidate"
  \/ /\ state = "ReviewBudget" /\ state' = "Review" /\ event' = "Submit"
  \/ /\ state = "ReviewBudget" /\ state' = "Commit" /\ event' = "Oversized"
  \/ /\ state = "Review" /\ state' = "Review" /\ event' = "Correct"
  \/ /\ state = "Review" /\ state' = "Failed" /\ event' = "Invalid"
  \/ /\ state = "Review" /\ state' = "Commit" /\ event' = "Approved"
  \/ /\ state = "Review" /\ state' = "Commit" /\ event' = "Rejected"
  \/ /\ state = "Review" /\ state' = "Commit" /\ event' = "Exhausted"
  \/ /\ state = "Commit" /\ state' = "Inspect" /\ event' = "NextItem"
  \/ /\ state = "Commit" /\ state' = "Ready" /\ event' = "NextBatch"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
