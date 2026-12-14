---- MODULE DreamingBatchSafety ----
EXTENDS DreamingBatch
VARIABLES previous, reviewed
SafetyInit == Init /\ previous=state /\ reviewed=FALSE
Step ==
  /\ Next
  /\ previous'=state
  /\ reviewed'=IF state'="Inspect" THEN FALSE ELSE (reviewed \/ state="Review")
SafetySpec == SafetyInit /\ [][Step]_<<state,event,previous,reviewed>>
ApprovalNeedsReview == event="Approved" => (reviewed /\ previous="Review" /\ state="Commit")
SplitReplans == event="Split" => state="Ready"
NoTruncatedApproval == event="Exhausted" => state="Commit"
NoInvalidCommit == event="Invalid" => state="Failed"
NoEarlyFinish == state="Completed" => (previous="Ready" /\ event="Finish")
====
