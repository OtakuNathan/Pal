---- MODULE LocalResidentTextSafety ----
EXTENDS LocalResidentTextPhase, Naturals
\* The actual channel phase is generated. Route identity, terminal credit,
\* physical output and host-loan return remain explicit runtime guards.
VARIABLES rootHeld, loan, joined, route, terminal, next, output, attempts, priorRoute, claimed, last
Limit == 2
vars == <<state,event,rootHeld,loan,joined,route,terminal,next,output,attempts,priorRoute,claimed,last>>
SafetyInit ==
  /\ Init /\ rootHeld=TRUE /\ loan=TRUE /\ joined=FALSE
  /\ route=0 /\ terminal=FALSE /\ next=1 /\ output=0 /\ attempts=[r \in 1..Limit |-> 0]
  /\ priorRoute=0 /\ claimed=0 /\ last="init"
Start ==
  /\ Next /\ event'="Start" /\ last'="start"
  /\ UNCHANGED <<rootHeld,loan,joined,route,terminal,next,output,attempts,claimed>>
Offer ==
  /\ state="Serving" /\ route=0 /\ next<=Limit
  /\ route'=next /\ next'=next+1 /\ terminal'=FALSE /\ last'="offer"
  /\ UNCHANGED <<state,event,rootHeld,loan,joined,output,attempts,claimed>>
Exact ==
  /\ route#0 /\ \E candidate \in 1..Limit: candidate=route /\ claimed'=candidate
Reply ==
  /\ state \in {"Serving","Draining"} /\ Exact /\ ~terminal
  /\ terminal'=TRUE /\ attempts'=[attempts EXCEPT ![route]=@+1] /\ output' \in {output,output+1}
  /\ last'="reply" /\ UNCHANGED <<state,event,rootHeld,loan,joined,route,next>>
Settle ==
  /\ state \in {"Serving","Draining"} /\ Exact
  /\ attempts'=IF terminal THEN attempts ELSE [attempts EXCEPT ![route]=@+1]
  /\ output' \in (IF terminal THEN {output} ELSE {output,output+1})
  /\ route'=0 /\ terminal'=FALSE /\ last'="settle"
  /\ UNCHANGED <<state,event,rootHeld,loan,joined,next>>
OutputJoin ==
  /\ output>0 /\ output'=output-1 /\ last'="output"
  /\ UNCHANGED <<state,event,rootHeld,loan,joined,route,terminal,next,attempts,claimed>>
Stop ==
  /\ Next /\ event'="Stop" /\ last'="stop"
  /\ UNCHANGED <<rootHeld,loan,joined,route,terminal,next,output,attempts,claimed>>
Close ==
  /\ route=0 /\ output=0 /\ Next /\ event'="Close" /\ last'="close"
  /\ UNCHANGED <<rootHeld,loan,joined,route,terminal,next,output,attempts,claimed>>
PhysicalJoin ==
  /\ state="Closing" /\ ~joined /\ joined'=TRUE /\ last'="physical"
  /\ UNCHANGED <<state,event,rootHeld,loan,route,terminal,next,output,attempts,claimed>>
Finish ==
  /\ joined /\ Next /\ event'="Joined" /\ last'="joined"
  /\ UNCHANGED <<rootHeld,loan,joined,route,terminal,next,output,attempts,claimed>>
ReturnHost ==
  /\ state="Closed" /\ joined /\ loan
  /\ loan'=FALSE /\ rootHeld'=FALSE /\ last'="host-return"
  /\ UNCHANGED <<state,event,joined,route,terminal,next,output,attempts,claimed>>
SafetyNext ==
  /\ (Start \/ Offer \/ Reply \/ Settle \/ OutputJoin \/ Stop \/ Close \/ PhysicalJoin \/ Finish \/ ReturnHost)
  /\ priorRoute'=route
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
ExactRoute == last \in {"reply","settle"} => priorRoute#0 /\ claimed=priorRoute
OneTerminal == \A r \in 1..Limit: attempts[r]<=1
NoOfferAfterStop == last="offer" => state="Serving"
CloseDrains == state \in {"Closing","Closed"} => route=0 /\ output=0
RootUntilPhysicalJoin == ~rootHeld => joined /\ state="Closed" /\ ~loan
====
