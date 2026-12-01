---- MODULE AuxStreamSafety ----
EXTENDS ShapeStreamPhase
VARIABLES operation,submitted,physical,staged,result,last
vars == <<state,event,operation,submitted,physical,staged,result,last>>
Operations == {"generate","count","compact"}
SafetyInit ==
  /\ Init /\ operation \in Operations
  /\ submitted=FALSE /\ physical=FALSE /\ staged=FALSE /\ result="none" /\ last="init"
Submit ==
  /\ Next /\ event'="Submit" /\ submitted'=TRUE /\ last'="submit"
  /\ UNCHANGED <<operation,physical,staged,result>>
Refuse ==
  /\ Next /\ event'="Refuse" /\ result'="failure" /\ last'="refuse"
  /\ UNCHANGED <<operation,submitted,physical,staged>>
Cancel ==
  /\ Next /\ event'="Cancel" /\ last'="cancel"
  /\ UNCHANGED <<operation,submitted,physical,staged,result>>
Stage ==
  /\ Next /\ event'="Stage" /\ staged'=TRUE /\ last'="stage"
  /\ UNCHANGED <<operation,submitted,physical,result>>
Receipt ==
  /\ submitted /\ ~physical /\ state \in {"Submitted","Cancelling","TerminalStaged"}
  /\ physical'=TRUE /\ last'="receipt"
  /\ UNCHANGED <<state,event,operation,submitted,staged,result>>
Join ==
  /\ Next /\ event'="Join"
  /\ (~submitted \/ physical)
  /\ result' \in (IF submitted /\ state#"Cancelling" /\ (~staged \/ operation="generate") THEN {operation,"failure","cancelled"} ELSE {"failure","cancelled"})
  /\ last'="join"
  /\ UNCHANGED <<operation,submitted,physical,staged>>
SafetyNext == Submit \/ Refuse \/ Cancel \/ Stage \/ Receipt \/ Join
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
SuccessExact == result \in Operations => result=operation
SuccessJoined == result \in Operations => submitted /\ physical /\ state="Joined"
AuxSuccessNotStaged == result \in {"count","compact"} => ~staged
NoEarlySettlement == result#"none" => state="Joined"
====
