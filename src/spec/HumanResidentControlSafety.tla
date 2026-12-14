---- MODULE HumanResidentControlSafety ----
EXTENDS HumanResidentControlPhase, Naturals
\* Generated control topology. Runtime custody of the exact DialogueWait
\* remains separate; this is the finite guard/publication abstraction.
VARIABLES active, recipe, target, scope, permit, serial, used, caller, priorScope, stopping, last, before
Peers == {1, 2}
Endpoints == {"a","b"}
Limit == 2
vars == <<state,event,active,recipe,target,scope,permit,serial,used,caller,priorScope,stopping,last,before>>
SafetyInit ==
  /\ Init /\ active="a" /\ recipe="a" /\ target="b"
  /\ scope=0 /\ permit=0 /\ serial=1 /\ used=[i \in 1..Limit |-> 0]
  /\ caller=0 /\ priorScope=0 /\ stopping=FALSE /\ last="init" /\ before="Idle"
StartCatalogue ==
  /\ ~stopping /\ Next /\ event'="CatalogueQuery"
  /\ scope' \in Peers /\ permit'=0 /\ last'="start"
  /\ UNCHANGED <<active,recipe,target,serial,used,caller,priorScope,stopping>>
StartSwitch ==
  /\ ~stopping /\ Next /\ event'="SwitchQuery"
  /\ scope' \in Peers /\ target' \in Endpoints /\ permit'=0 /\ last'="start"
  /\ UNCHANGED <<active,recipe,serial,used,caller,priorScope,stopping>>
Route ==
  /\ Next /\ event'="RouteBound" /\ last'="route"
  /\ UNCHANGED <<active,recipe,target,scope,permit,serial,used,caller,priorScope,stopping>>
Publish ==
  /\ state="Advice" /\ Next /\ event'="Finish" /\ serial<=Limit
  /\ permit'=serial /\ serial'=serial+1 /\ last'="publish"
  /\ UNCHANGED <<active,recipe,target,scope,used,caller,priorScope,stopping>>
Confirm ==
  /\ ~stopping /\ Next /\ event'="ConfirmQuery" /\ permit#0
  /\ caller' \in Peers /\ caller'=scope /\ priorScope'=scope
  /\ used'=[used EXCEPT ![permit]=@+1] /\ permit'=0 /\ last'="confirm"
  /\ UNCHANGED <<active,recipe,target,scope,serial,stopping>>
Commit ==
  /\ Next /\ event'="SelectionCommitted"
  /\ active'=target /\ last'="commit"
  /\ UNCHANGED <<recipe,target,scope,permit,serial,used,caller,priorScope,stopping>>
Rebind ==
  /\ state="Rebind" /\ Next /\ event'="Finish"
  /\ recipe' \in {active,"none"} /\ last'="rebind"
  /\ UNCHANGED <<active,target,scope,permit,serial,used,caller,priorScope,stopping>>
Refused ==
  /\ state \in {"Catalogue","TargetRoute","Advice","Confirm"} /\ Next /\ event'="Finish"
  /\ recipe' \in (IF state="Confirm" THEN {recipe,"none"} ELSE {recipe}) /\ last'="refused"
  /\ UNCHANGED <<active,target,scope,permit,serial,used,caller,priorScope,stopping>>
Ordinary ==
  /\ state="Idle" /\ ~stopping /\ recipe=active
  /\ permit'=0 /\ scope' \in Peers /\ last'="ordinary"
  /\ UNCHANGED <<state,event,active,recipe,target,serial,used,caller,priorScope,stopping>>
Retire ==
  /\ state="Idle" /\ ~stopping /\ permit'=0 /\ scope' \in Peers /\ last'="retire"
  /\ UNCHANGED <<state,event,active,recipe,target,serial,used,caller,priorScope,stopping>>
Stop ==
  /\ ~stopping /\ state#"Closed" /\ stopping'=TRUE /\ last'="stop"
  /\ UNCHANGED <<state,event,active,recipe,target,scope,permit,serial,used,caller,priorScope>>
Close ==
  /\ stopping /\ Next /\ event'="Close" /\ permit'=0 /\ last'="close"
  /\ UNCHANGED <<active,recipe,target,scope,serial,used,caller,priorScope,stopping>>
SafetyNext ==
  /\ (StartCatalogue \/ StartSwitch \/ Route \/ Publish \/ Confirm \/ Commit \/ Rebind \/ Refused \/ Ordinary \/ Retire \/ Stop \/ Close)
  /\ before'=state
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
ExactScope == last="confirm" => caller=priorScope
OneConfirm == \A i \in 1..Limit: used[i]<=1
IdleRecipe == state="Idle" => recipe \in {active,"none"}
NoOrdinaryDuringControl == last="ordinary" => before="Idle"
NoAdmissionAfterStop == last \in {"start","confirm","ordinary"} => ~stopping
CloseAfterJoin == state="Closed" => before="Idle" /\ permit=0
====
