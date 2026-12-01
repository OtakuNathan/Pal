---- MODULE JsonExchangeSafety ----
EXTENDS JsonExchangePhase
VARIABLES head,rejected,physical,lower,settled,last
vars == <<state,event,head,rejected,physical,lower,settled,last>>
SafetyInit ==
  /\ Init /\ head=FALSE /\ rejected=FALSE /\ physical=FALSE
  /\ lower=TRUE /\ settled=FALSE /\ last="init"
Head ==
  /\ state="WaitingHead" /\ Next /\ event'="Head"
  /\ head'=TRUE /\ last'="head"
  /\ UNCHANGED <<rejected,physical,lower,settled>>
Body ==
  /\ state="Receiving" /\ head /\ ~rejected /\ last'="body"
  /\ UNCHANGED <<state,event,head,rejected,physical,lower,settled>>
Reject ==
  /\ state \in {"WaitingHead","Receiving"} /\ Next /\ event'="Reject"
  /\ rejected'=TRUE /\ last'="reject"
  /\ UNCHANGED <<head,physical,lower,settled>>
Receipt ==
  /\ state \in {"WaitingHead","Receiving","Rejecting"} /\ ~physical
  /\ physical'=TRUE /\ last'="receipt"
  /\ UNCHANGED <<state,event,head,rejected,lower,settled>>
Join ==
  /\ state \in {"WaitingHead","Receiving","Rejecting"} /\ physical
  /\ Next /\ event'="Join" /\ lower'=FALSE /\ settled'=TRUE /\ last'="join"
  /\ UNCHANGED <<head,rejected,physical>>
Unresolved ==
  /\ state \in {"WaitingHead","Receiving","Rejecting"} /\ ~physical
  /\ Next /\ event'="Unresolved" /\ settled'=TRUE /\ last'="unresolved"
  /\ UNCHANGED <<head,rejected,physical,lower>>
SafetyNext == Head \/ Body \/ Reject \/ Receipt \/ Join \/ Unresolved
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
BodyAfterHead == last="body" => head /\ ~rejected
JoinedPhysical == state="Joined" => physical /\ ~lower /\ settled
UnresolvedRetains == state="Unresolved" => ~physical /\ lower /\ settled
SettlementExact == settled = (state \in {"Joined","Unresolved"})
====
