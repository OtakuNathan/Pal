---- MODULE ModelSocketParentRetrySafety ----
EXTENDS ModelSocketStreamPhase, Naturals
VARIABLES chained,fallback,seen,stale,physical,retries,safeRetry
vars == <<state,event,chained,fallback,seen,stale,physical,retries,safeRetry>>
SafetyInit ==
  /\ Init /\ chained \in BOOLEAN /\ fallback=chained
  /\ seen=FALSE /\ stale=FALSE /\ physical=FALSE /\ retries=0 /\ safeRetry=TRUE
Begin ==
  /\ Next /\ event' \in {"BeginOpen","BeginProbe","BeginSend","BeginReceive"}
  /\ physical'=FALSE /\ stale'=FALSE
  /\ UNCHANGED <<chained,fallback,seen,retries,safeRetry>>
Physical ==
  /\ state \in {"Opening","Probing","Sending","Receiving","CancelPending"} /\ ~physical
  /\ physical'=TRUE
  /\ UNCHANGED <<state,event,chained,fallback,seen,stale,retries,safeRetry>>
Evidence ==
  /\ state="Receiving" /\ ~physical /\ stale' \in BOOLEAN
  /\ UNCHANGED <<state,event,chained,fallback,seen,physical,retries,safeRetry>>
OtherJoin ==
  /\ physical /\ Next /\ event' \in {"OpenJoined","ProbeJoined","ProbeMiss","SendJoined"}
  /\ physical'=FALSE
  /\ UNCHANGED <<chained,fallback,seen,stale,retries,safeRetry>>
MessageJoined ==
  /\ physical /\ Next /\ event'="MessageJoined"
  /\ seen'=TRUE /\ fallback'=FALSE /\ physical'=FALSE
  /\ UNCHANGED <<chained,stale,retries,safeRetry>>
Stage ==
  /\ physical /\ Next /\ event'="Stage"
  /\ seen'=TRUE /\ fallback'=FALSE /\ physical'=FALSE
  /\ UNCHANGED <<chained,stale,retries,safeRetry>>
Retry ==
  /\ chained /\ fallback /\ ~seen /\ stale /\ physical /\ retries=0
  /\ Next /\ event'="Retry"
  /\ safeRetry'=(safeRetry /\ chained /\ fallback /\ ~seen /\ stale /\ physical /\ retries=0)
  /\ chained'=FALSE /\ fallback'=FALSE /\ stale'=FALSE /\ physical'=FALSE
  /\ retries'=retries+1
  /\ UNCHANGED seen
Cancel ==
  /\ Next /\ event'="Cancel"
  /\ fallback'=FALSE
  /\ UNCHANGED <<chained,seen,stale,physical,retries,safeRetry>>
Finish ==
  /\ Next /\ event' \in {"Fail","Join"}
  /\ fallback'=FALSE /\ physical'=FALSE
  /\ UNCHANGED <<chained,seen,stale,retries,safeRetry>>
SafetyNext == Begin \/ Physical \/ Evidence \/ OtherJoin \/ MessageJoined \/ Stage \/ Retry \/ Cancel \/ Finish
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
RetryProof == safeRetry
RetryBound == retries \in 0..1
FullAfterRetry == retries=1 => (~chained /\ ~fallback)
FallbackBeforeFrame == fallback => ~seen
====
