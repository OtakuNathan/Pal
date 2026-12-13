---- MODULE LocalResidentConfigurationSafety ----
EXTENDS LocalResidentTextPhase, Naturals
\* The common socket composition reserves one configuration directory
\* loan until the exact lane receipt. Its typed parser refusal has its
\* own physical outbox credit but never opens a domain operation.
VARIABLES main, route, kind, next, pin, pending, observed, output,
          humanJoined, configJoined, root, last, priorRoute, priorPending, priorMain
Limit == 3
Routes == 1..Limit
Kinds == {"identity","control","memory","cache"}
vars == <<state,event,main,route,kind,next,pin,pending,observed,output,
          humanJoined,configJoined,root,last,priorRoute,priorPending,priorMain>>
SafetyInit ==
  /\ Init /\ main="none" /\ route=0 /\ kind="none" /\ next=1 /\ pin=0 /\ pending=FALSE /\ observed=0 /\ output={}
  /\ humanJoined=FALSE /\ configJoined=FALSE /\ root=TRUE /\ last="init" /\ priorRoute=0 /\ priorPending=FALSE /\ priorMain="none"
Start ==
  /\ Next /\ event'="Start" /\ last'="start"
  /\ UNCHANGED <<main,route,kind,next,pin,pending,observed,output,humanJoined,configJoined,root>>
HumanBegin ==
  /\ state="Serving" /\ main="none" /\ route=0
  /\ main' \in {"ordinary","control","profile","side"} /\ last'="human-begin"
  /\ UNCHANGED <<state,event,route,kind,next,pin,pending,observed,output,humanJoined,configJoined,root>>
ProfileJoined ==
  /\ main="profile" /\ main'="control" /\ last'="profile-joined"
  /\ UNCHANGED <<state,event,route,kind,next,pin,pending,observed,output,humanJoined,configJoined,root>>
HumanFinish ==
  /\ main#"none" /\ main'="none" /\ last'="human-finish"
  /\ UNCHANGED <<state,event,route,kind,next,pin,pending,observed,output,humanJoined,configJoined,root>>
Offer ==
  /\ state="Serving" /\ route=0 /\ next<=Limit
  /\ kind' \in Kinds
  /\ (kind'="cache" => main="none") /\ (kind'="identity" => main#"profile")
  /\ route'=next /\ pin'=next /\ next'=next+1 /\ pending'=TRUE /\ last'="offer"
  /\ UNCHANGED <<state,event,main,observed,output,humanJoined,configJoined,root>>
Take ==
  /\ route#0 /\ pending
  /\ \E ticket \in Routes: ticket=route /\ observed'=ticket
  /\ pending'=FALSE /\ last'="take"
  /\ UNCHANGED <<state,event,main,route,kind,next,pin,output,humanJoined,configJoined,root>>
Settle ==
  /\ route#0 /\ ~pending /\ pin=route
  /\ output'=output \cup {route} /\ route'=0 /\ pin'=0 /\ kind'="none" /\ last'="settle"
  /\ UNCHANGED <<state,event,main,next,pending,observed,humanJoined,configJoined,root>>
ParserRefusal ==
  /\ state="Serving" /\ route=0 /\ next<=Limit
  /\ output'=output \cup {next} /\ next'=next+1 /\ last'="parser"
  /\ UNCHANGED <<state,event,main,route,kind,pin,pending,observed,humanJoined,configJoined,root>>
OutputJoin ==
  /\ \E credit \in output: output'=output \ {credit}
  /\ last'="output"
  /\ UNCHANGED <<state,event,main,route,kind,next,pin,pending,observed,humanJoined,configJoined,root>>
Stop ==
  /\ Next /\ event'="Stop" /\ last'="stop"
  /\ UNCHANGED <<main,route,kind,next,pin,pending,observed,output,humanJoined,configJoined,root>>
Close ==
  /\ main="none" /\ route=0 /\ pin=0 /\ output={} /\ Next /\ event'="Close" /\ last'="close"
  /\ UNCHANGED <<main,route,kind,next,pin,pending,observed,output,humanJoined,configJoined,root>>
HumanJoin ==
  /\ state="Closing" /\ ~humanJoined /\ humanJoined'=TRUE /\ last'="human-join"
  /\ UNCHANGED <<state,event,main,route,kind,next,pin,pending,observed,output,configJoined,root>>
ConfigJoin ==
  /\ state="Closing" /\ ~configJoined /\ configJoined'=TRUE /\ last'="config-join"
  /\ UNCHANGED <<state,event,main,route,kind,next,pin,pending,observed,output,humanJoined,root>>
Finish ==
  /\ humanJoined /\ configJoined /\ Next /\ event'="Joined" /\ last'="joined"
  /\ UNCHANGED <<main,route,kind,next,pin,pending,observed,output,humanJoined,configJoined,root>>
ReturnRoot ==
  /\ state="Closed" /\ root /\ root'=FALSE /\ last'="root"
  /\ UNCHANGED <<state,event,main,route,kind,next,pin,pending,observed,output,humanJoined,configJoined>>
SafetyNext ==
  /\ (Start \/ HumanBegin \/ ProfileJoined \/ HumanFinish \/ Offer \/ Take \/ Settle \/ ParserRefusal \/ OutputJoin \/ Stop \/ Close \/ HumanJoin \/ ConfigJoin \/ Finish \/ ReturnRoot)
  /\ priorRoute'=route /\ priorPending'=pending /\ priorMain'=main
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
PinUntilReceipt == route=pin
ExactReceipt == last="take" => observed=priorRoute
CacheExclusive == kind="cache" => main="none"
IdentityExclusive == kind="identity" => main#"profile"
NoHumanOvertake == last="human-begin" => priorRoute=0
SettleAfterReceipt == last="settle" => ~priorPending
ParserNotDomain == last="parser" => route=0 /\ pin=0 /\ ~pending
DrainBeforeClose == state \in {"Closing","Closed"} => route=0 /\ pin=0 /\ output={} /\ ~pending
RootAfterBothJoined == ~root => state="Closed" /\ humanJoined /\ configJoined
====
