---- MODULE LocalResidentUserRouteSafety ----
EXTENDS LocalResidentTextPhase, Naturals
\* The generated local lifecycle remains the phase authority.
\* This model refines the single reserved FF route publication receipt.
\* Join and dispatch are separate abstract steps (one owner callback in C++).
VARIABLES route, next, receipt, observed, published, dispatched, refused,
          priorRoute, priorReceipt, priorState, last, target, live, acted
Limit == 2
Routes == 1..Limit
vars == <<state,event,route,next,receipt,observed,published,dispatched,refused,
          priorRoute,priorReceipt,priorState,last,target,live,acted>>
SafetyInit ==
  /\ Init /\ route=0 /\ next=1 /\ receipt="none" /\ observed=0
  /\ published=0 /\ dispatched={} /\ refused={}
  /\ priorRoute=0 /\ priorReceipt="none" /\ priorState=state /\ last="init"
  /\ target=0 /\ live=0 /\ acted=0
Start ==
  /\ Next /\ event'="Start" /\ last'="start"
  /\ UNCHANGED <<route,next,receipt,observed,published,dispatched,refused,target,live,acted>>
Offer ==
  /\ state="Serving" /\ route=0 /\ next<=Limit
  /\ route'=next /\ next'=next+1 /\ receipt'="pending" /\ last'="offer"
  /\ UNCHANGED <<state,event,observed,published,dispatched,refused,live,acted>>
  /\ target'=live
Join ==
  /\ route#0 /\ receipt="pending"
  /\ \E candidate \in Routes: candidate=route /\ observed'=candidate
  /\ receipt' \in {"ok","refused","visible-failure"}
  /\ published'=IF receipt'="refused" THEN published ELSE route
  /\ last'="join"
  /\ UNCHANGED <<state,event,route,next,dispatched,refused,target,live,acted>>
Dispatch ==
  /\ state="Serving" /\ route#0 /\ receipt="ok"
  /\ dispatched'=dispatched \cup {route} /\ route'=0 /\ receipt'="none" /\ last'="dispatch"
  /\ UNCHANGED <<state,event,next,observed,published,refused,target,live>>
  /\ acted'=IF target=live THEN target ELSE 0
Refuse ==
  /\ route#0 /\ receipt# "pending" /\ (receipt# "ok" \/ state# "Serving")
  /\ refused'=refused \cup {route} /\ route'=0 /\ receipt'="none" /\ last'="refuse"
  /\ UNCHANGED <<state,event,next,observed,published,dispatched,target,live,acted>>
Stop ==
  /\ Next /\ event'="Stop" /\ last'="stop"
  /\ UNCHANGED <<route,next,receipt,observed,published,dispatched,refused,target,live,acted>>
Close ==
  /\ route=0 /\ Next /\ event'="Close" /\ last'="close"
  /\ UNCHANGED <<route,next,receipt,observed,published,dispatched,refused,target,live,acted>>
Finish ==
  /\ Next /\ event'="Joined" /\ last'="joined"
  /\ UNCHANGED <<route,next,receipt,observed,published,dispatched,refused,target,live,acted>>
ActiveChanged ==
  /\ live' \in 0..Limit /\ last'="active-change"
  /\ UNCHANGED <<state,event,route,next,receipt,observed,published,dispatched,refused,target,acted>>
SafetyNext ==
  /\ (Start \/ Offer \/ Join \/ Dispatch \/ Refuse \/ ActiveChanged \/ Stop \/ Close \/ Finish)
  /\ priorRoute'=route /\ priorReceipt'=receipt /\ priorState'=state
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
ExactReceipt == last="join" => observed=priorRoute
NoOfferAfterStop == last="offer" => priorState="Serving"
NoOvertake == last="offer" => priorRoute=0
NoDispatchBeforeSave == last="dispatch" => priorReceipt="ok"
NoDispatchAfterStop == last="dispatch" => priorState="Serving"
PublishedBeforeDispatch == last="dispatch" => published=priorRoute
DrainBeforeClose == state \in {"Closing","Closed"} => route=0 /\ receipt="none"
SingleSettlement == dispatched \cap refused={}
NoRedirect == last="dispatch" => (acted=0 \/ acted=target)
====
