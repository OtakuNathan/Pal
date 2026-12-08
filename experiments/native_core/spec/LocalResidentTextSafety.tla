---- MODULE LocalResidentTextSafety ----
EXTENDS LocalResidentTextPhase, Naturals
\* The actual channel phase is generated. Route identity, terminal credit,
\* physical output and host-loan return remain explicit runtime guards.
VARIABLES rootHeld, loan, joined, route, terminal, next, output, attempts, priorRoute, claimed, last, kind, priorKind
Limit == 2
vars == <<state,event,rootHeld,loan,joined,route,terminal,next,output,attempts,priorRoute,claimed,last,kind,priorKind>>
SafetyInit ==
  /\ Init /\ rootHeld=TRUE /\ loan=TRUE /\ joined=FALSE
  /\ route=0 /\ terminal=FALSE /\ next=1 /\ output=0 /\ attempts=[r \in 1..Limit |-> 0]
  /\ priorRoute=0 /\ claimed=0 /\ last="init" /\ kind="none" /\ priorKind="none"
Start ==
  /\ Next /\ event'="Start" /\ last'="start"
  /\ UNCHANGED <<rootHeld,loan,joined,route,terminal,next,output,attempts,claimed,kind>>
Offer ==
  /\ state="Serving" /\ route=0 /\ next<=Limit
  /\ route'=next /\ next'=next+1 /\ terminal'=FALSE /\ last'="offer"
  /\ kind' \in {"text","control"}
  /\ UNCHANGED <<state,event,rootHeld,loan,joined,output,attempts,claimed>>
Exact ==
  /\ route#0 /\ \E candidate \in 1..Limit: candidate=route /\ claimed'=candidate
Reply ==
  /\ state \in {"Serving","Draining"} /\ kind="text" /\ Exact /\ ~terminal
  /\ terminal'=TRUE /\ attempts'=[attempts EXCEPT ![route]=@+1] /\ output' \in {output,output+1}
  /\ last'="reply" /\ UNCHANGED <<state,event,rootHeld,loan,joined,route,next,kind>>
Settle ==
  /\ state \in {"Serving","Draining"} /\ kind="text" /\ Exact
  /\ attempts'=IF terminal THEN attempts ELSE [attempts EXCEPT ![route]=@+1]
  /\ output' \in (IF terminal THEN {output} ELSE {output,output+1})
  /\ route'=0 /\ terminal'=FALSE /\ last'="settle" /\ kind'="none"
  /\ UNCHANGED <<state,event,rootHeld,loan,joined,next>>
\* A control has no intermediate text-effect reply. Its domain receipt
\* is the only terminal claim, including after admission has stopped.
ControlSettle ==
  /\ state \in {"Serving","Draining"} /\ kind="control" /\ Exact
  /\ attempts'=[attempts EXCEPT ![route]=@+1] /\ output' \in {output,output+1}
  /\ route'=0 /\ terminal'=FALSE /\ last'="control-settle" /\ kind'="none"
  /\ UNCHANGED <<state,event,rootHeld,loan,joined,next>>
OutputJoin ==
  /\ output>0 /\ output'=output-1 /\ last'="output"
  /\ UNCHANGED <<state,event,rootHeld,loan,joined,route,terminal,next,attempts,claimed,kind>>
Stop ==
  /\ Next /\ event'="Stop" /\ last'="stop"
  /\ UNCHANGED <<rootHeld,loan,joined,route,terminal,next,output,attempts,claimed,kind>>
Close ==
  /\ route=0 /\ output=0 /\ Next /\ event'="Close" /\ last'="close"
  /\ UNCHANGED <<rootHeld,loan,joined,route,terminal,next,output,attempts,claimed,kind>>
PhysicalJoin ==
  /\ state="Closing" /\ ~joined /\ joined'=TRUE /\ last'="physical"
  /\ UNCHANGED <<state,event,rootHeld,loan,route,terminal,next,output,attempts,claimed,kind>>
Finish ==
  /\ joined /\ Next /\ event'="Joined" /\ last'="joined"
  /\ UNCHANGED <<rootHeld,loan,joined,route,terminal,next,output,attempts,claimed,kind>>
ReturnHost ==
  /\ state="Closed" /\ joined /\ loan
  /\ loan'=FALSE /\ rootHeld'=FALSE /\ last'="host-return"
  /\ UNCHANGED <<state,event,joined,route,terminal,next,output,attempts,claimed,kind>>
SafetyNext ==
  /\ (Start \/ Offer \/ Reply \/ Settle \/ ControlSettle \/ OutputJoin \/ Stop \/ Close \/ PhysicalJoin \/ Finish \/ ReturnHost)
  /\ priorRoute'=route /\ priorKind'=kind
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
ExactRoute == last \in {"reply","settle","control-settle"} => priorRoute#0 /\ claimed=priorRoute
OneTerminal == \A r \in 1..Limit: attempts[r]<=1
NoOfferAfterStop == last="offer" => state="Serving"
CloseDrains == state \in {"Closing","Closed"} => route=0 /\ output=0
ControlNoTextReply == last="reply" => priorKind="text"
ControlDrains == state \in {"Closing","Closed"} => kind#"control"
RootUntilPhysicalJoin == ~rootHeld => joined /\ state="Closed" /\ ~loan
====
