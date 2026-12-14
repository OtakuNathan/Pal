---- MODULE MemorySwapColdSelection ----
EXTENDS Naturals, FiniteSets
\* Payload selection around the existing generated durable Supersede
\* and background slot. A and B compete for the committed head; the
\* local stale row can be reconciled but a foreign unpublished row cannot.
Jobs == {"A","B"}
VARIABLES head,row,paused,bound,stale,foreign,chosen,token,seen,beforeStale,last
vars == <<head,row,paused,bound,stale,foreign,chosen,token,seen,beforeStale,last>>
Eligible == {j \in Jobs: head="current" /\ ~paused[j] /\ bound[j]}
ColdInit ==
  /\ head="current" /\ row=[j \in Jobs |-> 1]
  /\ paused=[j \in Jobs |-> j="B"] /\ bound=[j \in Jobs |-> TRUE]
  /\ stale=FALSE /\ foreign=FALSE /\ chosen="none"
  /\ token=[head |-> "current",row |-> 0]
  /\ seen=[head |-> "current",row |-> 0,paused |-> FALSE,bound |-> FALSE]
  /\ beforeStale=FALSE /\ last="init"
Scan ==
  /\ LET candidates == Eligible IN
     /\ chosen'=(IF Cardinality(candidates)=1 THEN CHOOSE j \in candidates: TRUE ELSE "none")
     /\ token'=[head |-> head,row |-> IF chosen'="none" THEN 0 ELSE row[chosen']]
     /\ stale'=(IF Cardinality(candidates)>1 THEN stale ELSE TRUE)
     /\ foreign'=foreign /\ beforeStale'=stale
     /\ last'=(IF Cardinality(candidates)>1 THEN "ambiguous" ELSE "scan")
  /\ UNCHANGED <<head,row,paused,bound,seen>>
ChangeRow ==
  /\ \E j \in Jobs:
     /\ row[j]<2 /\ row'=[row EXCEPT ![j]=@+1]
     /\ \E p \in BOOLEAN: paused'=[paused EXCEPT ![j]=p]
  /\ last'="row_change"
  /\ UNCHANGED <<head,bound,stale,foreign,chosen,token,seen,beforeStale>>
ChangeHead ==
  /\ head'=(IF head="current" THEN "other" ELSE "current") /\ last'="head_change"
  /\ UNCHANGED <<row,paused,bound,stale,foreign,chosen,token,seen,beforeStale>>
ChangeBinding ==
  /\ \E j \in Jobs: bound'=[bound EXCEPT ![j]=~@]
  /\ last'="binding_change"
  /\ UNCHANGED <<head,row,paused,stale,foreign,chosen,token,seen,beforeStale>>
ObserveExact ==
  /\ chosen \in Jobs /\ token.row#0
  /\ head=token.head /\ row[chosen]=token.row /\ ~paused[chosen] /\ bound[chosen]
  /\ seen'=[head |-> head,row |-> row[chosen],paused |-> paused[chosen],bound |-> bound[chosen]]
  /\ UNCHANGED <<head,row,paused,bound,stale,foreign,chosen,token,beforeStale>>
Claim == ObserveExact /\ last'="claim"
RecordRefusal == ObserveExact /\ last'="record_failure"
ColdNext == Scan \/ ChangeRow \/ ChangeHead \/ ChangeBinding \/ Claim \/ RecordRefusal
ColdSpec == ColdInit /\ [][ColdNext]_vars
SelectionEligible == last="scan" /\ chosen#"none" => chosen \in Eligible /\ Cardinality(Eligible)=1
AmbiguityAtomic == last="ambiguous" => chosen="none" /\ stale=beforeStale
ForeignUntouched == ~foreign
ExactColdHead == last \in {"claim","record_failure"} => seen.head=token.head
ExactColdRow == last \in {"claim","record_failure"} => seen.row=token.row
NoPausedClaim == last \in {"claim","record_failure"} => ~seen.paused /\ seen.bound
====
