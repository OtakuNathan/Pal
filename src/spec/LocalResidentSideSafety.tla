---- MODULE LocalResidentSideSafety ----
EXTENDS LocalResidentTextPhase, Naturals
\* The common loop's independent route and physical receive credits.
\* SideQuestionPhase and DialogueParallelSideSafety specify the model
\* owner's internal phases; this companion checks the adapter guards.
VARIABLES main, kind, side, next, awaits, physical, attempts, claimed,
          last, priorMain, priorSide, priorAwaits
Limit == 3
Routes == 1..Limit
vars == <<state,event,main,kind,side,next,awaits,physical,attempts,claimed,
          last,priorMain,priorSide,priorAwaits>>
SafetyInit ==
  /\ Init /\ main=0 /\ kind="none" /\ side=0 /\ next=1
  /\ awaits={} /\ physical={} /\ attempts=[r \in Routes |-> 0] /\ claimed=0
  /\ last="init" /\ priorMain=0 /\ priorSide=0 /\ priorAwaits={}
Start ==
  /\ Next /\ event'="Start" /\ last'="start"
  /\ UNCHANGED <<main,kind,side,next,awaits,physical,attempts,claimed>>
OfferMain ==
  /\ state="Serving" /\ main=0 /\ side=0 /\ next<=Limit
  /\ main'=next /\ next'=next+1 /\ kind' \in {"ordinary","control"}
  /\ awaits'=awaits \cup {main'} /\ last'="main-offer"
  /\ UNCHANGED <<state,event,side,physical,attempts,claimed>>
OfferSide ==
  /\ state="Serving" /\ side=0 /\ kind#"control" /\ next<=Limit
  /\ side'=next /\ next'=next+1 /\ awaits'=awaits \cup {side'} /\ last'="side-offer"
  /\ UNCHANGED <<state,event,main,kind,physical,attempts,claimed>>
MainTake ==
  /\ main#0 /\ main \in awaits
  /\ \E observed \in Routes: observed=main /\ claimed'=observed
  /\ awaits'=awaits \ {claimed'} /\ last'="main-take"
  /\ UNCHANGED <<state,event,main,kind,side,next,physical,attempts>>
SideTake ==
  /\ side#0 /\ side \in awaits
  /\ \E observed \in Routes: observed=side /\ claimed'=observed
  /\ awaits'=awaits \ {claimed'} /\ last'="side-take"
  /\ UNCHANGED <<state,event,main,kind,side,next,physical,attempts>>
MainSettle ==
  /\ main#0 /\ main \notin awaits
  /\ physical'=physical \cup {main} /\ attempts'=[attempts EXCEPT ![main]=@+1]
  /\ main'=0 /\ kind'="none" /\ last'="main-settle"
  /\ UNCHANGED <<state,event,side,next,awaits,claimed>>
SideSettle ==
  /\ side#0 /\ side \notin awaits
  /\ physical'=physical \cup {side} /\ attempts'=[attempts EXCEPT ![side]=@+1]
  /\ side'=0 /\ last'="side-settle"
  /\ UNCHANGED <<state,event,main,kind,next,awaits,claimed>>
Interrupt ==
  /\ state="Serving" /\ ((main#0 /\ kind="ordinary") \/ side#0)
  /\ claimed'=(IF main#0 THEN main ELSE side) /\ last'="interrupt"
  /\ UNCHANGED <<state,event,main,kind,side,next,awaits,physical,attempts>>
OutputJoin ==
  /\ \E route \in physical: physical'=physical \ {route}
  /\ last'="output"
  /\ UNCHANGED <<state,event,main,kind,side,next,awaits,attempts,claimed>>
Stop ==
  /\ Next /\ event'="Stop" /\ last'="stop"
  /\ UNCHANGED <<main,kind,side,next,awaits,physical,attempts,claimed>>
Close ==
  /\ main=0 /\ side=0 /\ physical={} /\ Next /\ event'="Close" /\ last'="close"
  /\ UNCHANGED <<main,kind,side,next,awaits,physical,attempts,claimed>>
Finished ==
  /\ Next /\ event'="Joined" /\ last'="joined"
  /\ UNCHANGED <<main,kind,side,next,awaits,physical,attempts,claimed>>
SafetyNext ==
  /\ (Start \/ OfferMain \/ OfferSide \/ MainTake \/ SideTake \/ MainSettle \/ SideSettle \/ Interrupt \/ OutputJoin \/ Stop \/ Close \/ Finished)
  /\ priorMain'=main /\ priorSide'=side /\ priorAwaits'=awaits
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
ExactMain == last="main-take" => claimed=priorMain /\ (priorSide \in priorAwaits => priorSide \in awaits)
ExactSide == last="side-take" => claimed=priorSide /\ (priorMain \in priorAwaits => priorMain \in awaits)
Exclusive == kind="control" => side=0
NoOvertake == last="main-offer" => priorSide=0
JoinedBeforeTerminal == last="side-settle" => priorSide \notin priorAwaits
InterruptMainFirst == last="interrupt" => claimed=(IF priorMain#0 THEN priorMain ELSE priorSide)
OneTerminal == \A r \in Routes: attempts[r]<=1
DrainBeforeClose == state \in {"Closing","Closed"} => main=0 /\ side=0 /\ awaits={} /\ physical={}
====
