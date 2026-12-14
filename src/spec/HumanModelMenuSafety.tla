---- MODULE HumanModelMenuSafety ----
EXTENDS HumanResidentControlPhase, Naturals
\* The exact one-use native PendingControl owns a detached model menu.
\* Only a matching human scope, revision, current catalogue and live
\* deadline can yield one of its fixed Model/Think commands.
VARIABLES scope, generation, serial, card, cardGeneration, expired,
          requested, expected, caller, expectedScope, issuedGeneration, used, last, wasExpired
Peers == {1,2}
Limit == 3
vars == <<state,event,scope,generation,serial,card,cardGeneration,expired,
          requested,expected,caller,expectedScope,issuedGeneration,used,last,wasExpired>>
MenuInit ==
  /\ Init /\ scope=0 /\ generation=1 /\ serial=1 /\ card=0 /\ cardGeneration=0 /\ expired=FALSE
  /\ requested=0 /\ expected=0 /\ caller=0 /\ expectedScope=0 /\ issuedGeneration=0
  /\ used=[i \in 1..Limit |-> 0] /\ last="init" /\ wasExpired=FALSE
Start ==
  /\ Next /\ event'="CatalogueQuery" /\ scope' \in Peers
  /\ card'=0 /\ expired'=FALSE /\ last'="start"
  /\ UNCHANGED <<generation,serial,cardGeneration,requested,expected,caller,expectedScope,issuedGeneration,used,wasExpired>>
Publish ==
  /\ state="Catalogue" /\ Next /\ event'="Finish" /\ serial<=Limit
  /\ card'=serial /\ serial'=serial+1 /\ cardGeneration'=generation /\ expired'=FALSE /\ last'="publish"
  /\ UNCHANGED <<scope,generation,requested,expected,caller,expectedScope,issuedGeneration,used,wasExpired>>
Select ==
  /\ state="Idle" /\ card#0 /\ ~expired /\ cardGeneration=generation
  /\ Next /\ event' \in {"CatalogueQuery","SwitchQuery"}
  /\ requested' \in 1..Limit /\ requested'=card /\ expected'=card
  /\ caller' \in Peers /\ caller'=scope /\ expectedScope'=scope
  /\ issuedGeneration'=cardGeneration /\ wasExpired'=expired /\ last'="select"
  /\ used'=[used EXCEPT ![requested']=@+1] /\ card'=0
  /\ UNCHANGED <<scope,generation,serial,cardGeneration,expired>>
Expire ==
  /\ state="Idle" /\ card#0 /\ ~expired /\ expired'=TRUE /\ last'="expire"
  /\ UNCHANGED <<state,event,scope,generation,serial,card,cardGeneration,requested,expected,caller,expectedScope,issuedGeneration,used,wasExpired>>
ChangeCatalogue ==
  /\ state="Idle" /\ generation=1 /\ generation'=2 /\ last'="change"
  /\ UNCHANGED <<state,event,scope,serial,card,cardGeneration,expired,requested,expected,caller,expectedScope,issuedGeneration,used,wasExpired>>
Retire ==
  /\ state="Idle" /\ card#0 /\ card'=0 /\ last'="retire"
  /\ UNCHANGED <<state,event,scope,generation,serial,cardGeneration,expired,requested,expected,caller,expectedScope,issuedGeneration,used,wasExpired>>
Route ==
  /\ Next /\ event'="RouteBound" /\ last'="route"
  /\ UNCHANGED <<scope,generation,serial,card,cardGeneration,expired,requested,expected,caller,expectedScope,issuedGeneration,used,wasExpired>>
Finish ==
  /\ state \in {"Catalogue","TargetRoute","Advice"} /\ Next /\ event'="Finish" /\ last'="finish"
  /\ UNCHANGED <<scope,generation,serial,card,cardGeneration,expired,requested,expected,caller,expectedScope,issuedGeneration,used,wasExpired>>
Close ==
  /\ Next /\ event'="Close" /\ card'=0 /\ last'="close"
  /\ UNCHANGED <<scope,generation,serial,cardGeneration,expired,requested,expected,caller,expectedScope,issuedGeneration,used,wasExpired>>
MenuNext == Start \/ Publish \/ Select \/ Expire \/ ChangeCatalogue \/ Retire \/ Route \/ Finish \/ Close
MenuSpec == MenuInit /\ [][MenuNext]_vars
ExactMenuRevision == last="select" => requested=expected
ExactMenuScope == last="select" => caller=expectedScope
ExactMenuGeneration == last="select" => issuedGeneration=generation
NotExpired == last="select" => ~wasExpired
OneSelection == \A i \in 1..Limit: used[i]<=1
====
