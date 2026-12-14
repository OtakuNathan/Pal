---- MODULE UnselectedModelSafety ----
EXTENDS HumanSessionPhase, Naturals, FiniteSets
Models == {1,2}
Choices == Models \cup {0}
VARIABLES active, durable, roster, generation, history, permit, permitGeneration,
          last, priorActive, priorDurable, priorRoster, priorHistory, priorPermit, priorGeneration
vars == <<state,event,active,durable,roster,generation,history,permit,permitGeneration,
          last,priorActive,priorDurable,priorRoster,priorHistory,priorPermit,priorGeneration>>

SafetyInit ==
  /\ Init /\ active=0 /\ durable \in Choices
  /\ roster \in SUBSET Models /\ generation=0 /\ history=0
  /\ permit=0 /\ permitGeneration=0 /\ last="init"
  /\ priorActive=0 /\ priorDurable=durable /\ priorRoster=roster
  /\ priorHistory=0 /\ priorPermit=0 /\ priorGeneration=0

Lifecycle ==
  /\ Next /\ event' \in {"Configure","Initialize","Consume","Close"}
  /\ last'="lifecycle"
  /\ UNCHANGED <<active,durable,roster,generation,history,permit,permitGeneration>>

Activate ==
  /\ Next /\ event'="Activate"
  /\ active'=durable /\ generation'=1 /\ last'="activate"
  /\ UNCHANGED <<durable,roster,history,permit,permitGeneration>>

Ordinary ==
  /\ Next /\ event'="Finish" /\ history<2
  /\ history'=IF active \in roster THEN history+1 ELSE history
  /\ permit'=0 /\ permitGeneration'=0 /\ last'="ordinary"
  /\ UNCHANGED <<active,durable,roster,generation>>

Advice ==
  /\ Next /\ event'="Finish" /\ permit' \in roster
  /\ permitGeneration'=generation /\ last'="advice"
  /\ UNCHANGED <<active,durable,roster,generation,history>>

Confirm ==
  /\ Next /\ event'="Finish" /\ permit \in roster /\ permitGeneration=generation /\ durable=active
  /\ active'=permit /\ durable'=permit /\ last'="confirm"
  /\ permit'=0 /\ permitGeneration'=0
  /\ UNCHANGED <<roster,generation,history>>

Refresh ==
  /\ Next /\ event'="Finish" /\ generation<2 /\ durable=active
  /\ roster' \in SUBSET Models /\ (active#0 => active \in roster')
  /\ generation'=generation+1 /\ last'="refresh"
  /\ permit'=0 /\ permitGeneration'=0
  /\ UNCHANGED <<active,durable,history>>

Refuse ==
  /\ Next /\ event'="Finish" /\ last'="refuse"
  /\ permit'=0 /\ permitGeneration'=0
  /\ UNCHANGED <<active,durable,roster,generation,history>>

External ==
  /\ state="Ready" /\ durable' \in Choices /\ last'="external"
  /\ UNCHANGED <<state,event,active,roster,generation,history,permit,permitGeneration>>

SafetyNext ==
  /\ (Lifecycle \/ Activate \/ Ordinary \/ Advice \/ Confirm \/ Refresh \/ Refuse \/ External)
  /\ priorActive'=active /\ priorDurable'=durable /\ priorRoster'=roster
  /\ priorHistory'=history /\ priorPermit'=permit /\ priorGeneration'=generation

SafetySpec == SafetyInit /\ [][SafetyNext]_vars
NoImplicitSelection == last \notin {"activate","confirm"} => active=priorActive
NoUnselectedDispatch == last="ordinary" /\ priorActive \notin priorRoster => history=priorHistory
RefreshExact == last="refresh" => priorDurable=priorActive /\ active=priorActive /\ durable=priorDurable /\
                                history=priorHistory /\ generation=priorGeneration+1
ConfirmExact == last="confirm" => priorPermit \in priorRoster /\ priorDurable=priorActive /\ active=priorPermit /\ durable=priorPermit
====
