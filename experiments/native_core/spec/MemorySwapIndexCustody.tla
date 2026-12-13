---- MODULE MemorySwapIndexCustody ----
EXTENDS Naturals
\* Payload custody layered on generated MemorySwapPhase. One held
\* provider worker; its observations do not own the generation head.
VARIABLES phase, head, row, bound, paused, token, observed, last
vars == <<phase,head,row,bound,paused,token,observed,last>>
Outcomes == {"pending", "indexed", "no_progress", "error", "read_only"}
IndexInit ==
  /\ phase="committed" /\ head="candidate" /\ row=1 /\ bound=TRUE /\ paused=FALSE
  /\ token=0
  /\ observed=[head |-> "other", row |-> 0, bound |-> FALSE, paused |-> FALSE, result |-> "error"]
  /\ last="init"
Prepare ==
  /\ phase \in {"committed", "indexing"} /\ head="candidate" /\ bound /\ ~paused
  /\ phase'="indexing" /\ token'=row /\ last'="prepare"
  /\ UNCHANGED <<head,row,bound,paused,observed>>
ChangeRow ==
  /\ row<3 /\ row'=row+1 /\ paused' \in BOOLEAN /\ last'="row_change"
  /\ UNCHANGED <<phase,head,bound,token,observed>>
ChangeHead ==
  /\ head'=(IF head="candidate" THEN "other" ELSE "candidate") /\ last'="head_change"
  /\ UNCHANGED <<phase,row,bound,paused,token,observed>>
ChangeBinding ==
  /\ bound'=~bound /\ last'="binding_change"
  /\ UNCHANGED <<phase,head,row,paused,token,observed>>
Complete ==
  /\ phase="indexing" /\ token#0 /\ token=row /\ head="candidate" /\ bound /\ ~paused
  /\ \E result \in Outcomes:
     /\ result="indexed"
     /\ observed'=[head |-> head,row |-> row,bound |-> bound,paused |-> paused,result |-> result]
  /\ phase'="complete" /\ last'="complete"
  /\ UNCHANGED <<head,row,bound,paused,token>>
Supersede ==
  /\ phase \in {"committed", "indexing"} /\ head="other" /\ ~paused
  /\ phase'="superseded" /\ last'="supersede"
  /\ UNCHANGED <<head,row,bound,paused,token,observed>>
RecordFailure ==
  /\ phase="indexing" /\ token#0 /\ token=row /\ (~paused \/ head="other")
  /\ observed'=[head |-> head,row |-> row,bound |-> bound,paused |-> paused,result |-> "error"]
  /\ phase'=(IF head="other" THEN "superseded" ELSE "indexing") /\ last'="failure"
  /\ UNCHANGED <<head,row,bound,paused,token>>
IndexNext == Prepare \/ ChangeRow \/ ChangeHead \/ ChangeBinding \/ Complete \/ Supersede \/ RecordFailure
IndexSpec == IndexInit /\ [][IndexNext]_vars
ExactIndexRow == last="complete" => observed.row=token
IndexCurrent == last="complete" => observed.head="candidate"
IndexBinding == last="complete" => observed.bound
IndexNotPaused == last="complete" => ~observed.paused
IndexSucceeded == last="complete" => observed.result="indexed"
FailureExactRow == last="failure" => observed.row=token
FailureSettlement == last="failure" => phase=(IF observed.head="other" THEN "superseded" ELSE "indexing")
FailureNotPaused == last="failure" /\ observed.head="candidate" => ~observed.paused
====
