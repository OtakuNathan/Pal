---- MODULE DreamingAttemptSafety ----
EXTENDS DreamingAttempt
VARIABLES current, previous, seenReview, staleWrite
SafetyInit ==
  /\ Init /\ previous=state /\ current=TRUE /\ seenReview=FALSE /\ staleWrite=FALSE
Settle ==
  /\ Next
  /\ current
  /\ staleWrite'=~current
  /\ seenReview'=(seenReview \/ event'="Reviewed")
  /\ previous'=state
  /\ UNCHANGED current
Replace ==
  /\ current
  /\ current'=FALSE
  /\ UNCHANGED <<state,event,previous,seenReview,staleWrite>>
SafetySpec == SafetyInit /\ [][Settle \/ Replace]_<<state,event,current,previous,seenReview,staleWrite>>
NoStaleWrite == ~staleWrite
NoEarlyPublication == (event="Published" => (previous="Publishing" /\ seenReview))
ReviewRequiresCommit == (event="Reviewed" => state="Publishing")
NoRevival == previous \notin {"Completed","Failed"}
NoFalseCompletion == state="Completed" => event \in {"NoChanges","Published"}
====
