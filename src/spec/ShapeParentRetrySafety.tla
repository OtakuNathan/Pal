---- MODULE ShapeParentRetrySafety ----
EXTENDS ShapeStreamPhase, Integers
\* Retry is an explicit same-endpoint transfer of the prebuilt full wire.
\* The generated relation owns the phase change; these guards model the
\* physical join, exact stale-parent evidence and one-shot fallback pin.
VARIABLES lower, physical, parent, fallback, stale, semantic, retries, safeRetry
vars == <<state,event,lower,physical,parent,fallback,stale,semantic,retries,safeRetry>>
SafetyInit ==
  /\ Init /\ lower=FALSE /\ physical=FALSE
  /\ parent \in BOOLEAN /\ fallback=parent
  /\ stale=FALSE /\ semantic=FALSE /\ retries=0 /\ safeRetry=TRUE
Submit ==
  /\ state="Prepared" /\ Next /\ event'="Submit"
  /\ lower'=TRUE /\ physical'=FALSE
  /\ UNCHANGED <<parent,fallback,stale,semantic,retries,safeRetry>>
Refuse ==
  /\ state="Prepared" /\ Next /\ event'="Refuse"
  /\ fallback'=FALSE
  /\ UNCHANGED <<lower,physical,parent,stale,semantic,retries,safeRetry>>
Stage ==
  /\ state="Submitted" /\ Next /\ event'="Stage"
  /\ UNCHANGED <<lower,physical,parent,fallback,stale,semantic,retries,safeRetry>>
Physical ==
  /\ lower /\ ~physical
  /\ physical'=TRUE
  /\ UNCHANGED <<state,event,lower,parent,fallback,stale,semantic,retries,safeRetry>>
Evidence ==
  /\ lower /\ ~physical
  /\ stale' \in BOOLEAN /\ semantic' \in BOOLEAN
  /\ UNCHANGED <<state,event,lower,parent,fallback,physical,retries,safeRetry>>
Retry ==
  /\ state \in {"Submitted","TerminalStaged"} /\ parent /\ fallback
  /\ physical /\ stale /\ ~semantic /\ retries=0
  /\ Next /\ event'="Retry"
  /\ safeRetry'=(safeRetry /\ parent /\ fallback /\ physical /\ stale /\ ~semantic /\ retries=0)
  /\ retries'=retries+1 /\ parent'=FALSE /\ fallback'=FALSE
  /\ lower'=FALSE /\ physical'=FALSE /\ stale'=FALSE /\ semantic'=FALSE
Cancel ==
  /\ state \in {"Prepared","CancelPrepared","Submitted","TerminalStaged","Cancelling"} /\ Next /\ event'="Cancel"
  /\ fallback'=FALSE
  /\ UNCHANGED <<lower,physical,parent,stale,semantic,retries,safeRetry>>
JoinPrepared ==
  /\ state \in {"Prepared","CancelPrepared"} /\ Next /\ event'="Join"
  /\ fallback'=FALSE
  /\ UNCHANGED <<lower,physical,parent,stale,semantic,retries,safeRetry>>
JoinActive ==
  /\ state \in {"Submitted","TerminalStaged","Cancelling"} /\ physical /\ Next /\ event'="Join"
  /\ lower'=FALSE /\ fallback'=FALSE
  /\ UNCHANGED <<physical,parent,stale,semantic,retries,safeRetry>>
SafetyNext == Submit \/ Refuse \/ Stage \/ Evidence \/ Physical \/ Retry \/ Cancel \/ JoinPrepared \/ JoinActive
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
LowerOwned == lower = (state \in {"Submitted","TerminalStaged","Cancelling"})
RetryProof == safeRetry
RetryBound == retries \in 0..1
FullReplayAfterRetry == retries=1 => (~parent /\ ~fallback)
====
