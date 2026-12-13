---- MODULE HumanResidentRefreshSafety ----
EXTENDS HumanResidentControlPhase, Naturals
\* A trusted inventory read is not catalogue publication. The read Lease
\* survives until the physical FF receipt. Model commit, controller
\* generation, and effect recipe fence join before terminal success.
VARIABLES held, joined, valid, modelGen, controllerGen, effectGen, recipeGen,
          selected, unresolved, stopping, last, before, priorGen, successful
Limit == 3
vars == <<state,event,held,joined,valid,modelGen,controllerGen,effectGen,recipeGen,
          selected,unresolved,stopping,last,before,priorGen,successful>>
SafetyInit ==
  /\ Init /\ held=FALSE /\ joined=FALSE /\ valid=FALSE
  /\ modelGen=1 /\ controllerGen=1 /\ effectGen=1 /\ selected \in BOOLEAN
  /\ recipeGen=(IF selected THEN 1 ELSE 0) /\ unresolved=FALSE /\ stopping=FALSE
  /\ last="init" /\ before="Idle" /\ priorGen=1 /\ successful=FALSE
Start ==
  /\ ~stopping /\ ~unresolved /\ modelGen<Limit /\ Next /\ event'="RefreshQuery"
  /\ held'=TRUE /\ joined'=FALSE /\ valid'=FALSE /\ last'="source-start" /\ successful'=FALSE
  /\ UNCHANGED <<modelGen,controllerGen,effectGen,recipeGen,selected,unresolved,stopping>>
SourceJoin ==
  /\ state="RefreshSource" /\ held /\ ~joined
  /\ held'=FALSE /\ joined'=TRUE /\ valid' \in BOOLEAN /\ last'="source-join"
  /\ UNCHANGED <<state,event,modelGen,controllerGen,effectGen,recipeGen,selected,unresolved,stopping,successful>>
SourceRefused ==
  /\ state="RefreshSource" /\ joined /\ ~valid /\ Next /\ event'="Finish" /\ last'="source-refused"
  /\ UNCHANGED <<held,joined,valid,modelGen,controllerGen,effectGen,recipeGen,selected,unresolved,stopping,successful>>
Candidate ==
  /\ joined /\ valid /\ ~held /\ Next /\ event'="RefreshSourceRead" /\ last'="candidate"
  /\ UNCHANGED <<held,joined,valid,modelGen,controllerGen,effectGen,recipeGen,selected,unresolved,stopping,successful>>
ReadyRefusal ==
  /\ state="RefreshCommit" /\ Next /\ event'="Finish" /\ last'="ready-refused"
  /\ UNCHANGED <<held,joined,valid,modelGen,controllerGen,effectGen,recipeGen,selected,unresolved,stopping,successful>>
Committed ==
  /\ state="RefreshCommit" /\ Next /\ event'="RefreshCommitted" /\ last'="committed"
  /\ modelGen'=modelGen+1 /\ controllerGen'=modelGen'
  /\ UNCHANGED <<held,joined,valid,effectGen,recipeGen,selected,unresolved,stopping,successful>>
Unready ==
  /\ state="RefreshCommit" /\ Next /\ event'="Finish" /\ last'="unready"
  /\ modelGen' \in {modelGen,modelGen+1} /\ controllerGen'=modelGen' /\ effectGen'=modelGen'
  /\ recipeGen'=0 /\ unresolved'=TRUE
  /\ UNCHANGED <<held,joined,valid,selected,stopping,successful>>
Rebind ==
  /\ state="Rebind" /\ Next /\ event'="Finish" /\ last'="rebound"
  /\ effectGen'=controllerGen /\ recipeGen'=(IF selected THEN modelGen ELSE 0) /\ successful'=TRUE
  /\ UNCHANGED <<held,joined,valid,modelGen,controllerGen,selected,unresolved,stopping>>
RebindRefused ==
  /\ state="Rebind" /\ Next /\ event'="Finish" /\ last'="bind-refused"
  /\ effectGen'=controllerGen /\ recipeGen'=0
  /\ UNCHANGED <<held,joined,valid,modelGen,controllerGen,selected,unresolved,stopping,successful>>
Ordinary ==
  /\ state="Idle" /\ ~stopping /\ ~unresolved /\ selected /\ recipeGen=modelGen /\ effectGen=modelGen
  /\ last'="ordinary"
  /\ UNCHANGED <<state,event,held,joined,valid,modelGen,controllerGen,effectGen,recipeGen,selected,unresolved,stopping,successful>>
Stop ==
  /\ ~stopping /\ state#"Closed" /\ stopping'=TRUE /\ last'="stop"
  /\ UNCHANGED <<state,event,held,joined,valid,modelGen,controllerGen,effectGen,recipeGen,selected,unresolved,successful>>
Close ==
  /\ stopping /\ ~held /\ Next /\ event'="Close" /\ last'="close"
  /\ UNCHANGED <<held,joined,valid,modelGen,controllerGen,effectGen,recipeGen,selected,unresolved,stopping,successful>>
SafetyNext ==
  /\ (Start \/ SourceJoin \/ SourceRefused \/ Candidate \/ ReadyRefusal \/ Committed \/ Unready \/ Rebind \/ RebindRefused \/ Ordinary \/ Stop \/ Close)
  /\ before'=state /\ priorGen'=modelGen
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
SourceLeaseUntilJoin == state="RefreshSource" /\ ~joined => held
SourceBeforeCandidate == state \in {"RefreshCommit","Rebind"} => joined /\ valid /\ ~held
ReadyRefusalPreservesGeneration == last \in {"source-refused","ready-refused"} => modelGen=priorGen
IdleGeneration == state="Idle" => modelGen=controllerGen /\ controllerGen=effectGen
IdleRecipe == state="Idle" => recipeGen \in {modelGen,0}
UnresolvedHasNoRecipe == unresolved => recipeGen=0
NoOrdinaryWithoutBinding == last="ordinary" => selected /\ recipeGen=modelGen /\ effectGen=modelGen /\ ~unresolved /\ before="Idle"
TerminalSuccessAfterBind == successful => modelGen=effectGen /\ recipeGen=(IF selected THEN modelGen ELSE 0)
NoNewAfterStop == last="source-start" => ~stopping
CloseAfterSourceJoin == state="Closed" => ~held /\ before="Idle"
====
