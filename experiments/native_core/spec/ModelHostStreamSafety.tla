---- MODULE ModelHostStreamSafety ----
EXTENDS ModelHostStreamPhase, Naturals
VARIABLES lower, generation, current, usedLower, usedGeneration, joined,
          last, priorState, priorLower, priorGeneration
vars == <<state,event,lower,generation,current,usedLower,usedGeneration,joined,last,priorState,priorLower,priorGeneration>>
SafetyInit ==
  /\ Init /\ lower=0 /\ generation=1 /\ current=1
  /\ usedLower=0 /\ usedGeneration=0 /\ joined=0 /\ last="init"
  /\ priorState=state /\ priorLower=0 /\ priorGeneration=generation
Publish ==
  /\ state="Prepared" /\ Next /\ event'="Publish" /\ lower' \in 1..2
  /\ last'="publish"
  /\ UNCHANGED <<generation,current,usedLower,usedGeneration,joined>>
Refuse ==
  /\ state="Prepared" /\ Next /\ event'="Refuse" /\ last'="refuse"
  /\ UNCHANGED <<lower,generation,current,usedLower,usedGeneration,joined>>
Reload ==
  /\ current=1 /\ current'=2 /\ last'="reload"
  /\ UNCHANGED <<state,event,lower,generation,usedLower,usedGeneration,joined>>
Pull ==
  /\ state="Open" /\ Next /\ event'="BeginPull"
  /\ usedLower'=lower /\ usedGeneration'=generation /\ last'="pull"
  /\ UNCHANGED <<lower,generation,current,joined>>
PullJoined ==
  /\ state="Pulling" /\ Next /\ event'="PullJoined" /\ last'="pull_joined"
  /\ UNCHANGED <<lower,generation,current,usedLower,usedGeneration,joined>>
DiscardActivity ==
  /\ state="Pulling" /\ last'="activity"
  /\ UNCHANGED <<state,event,lower,generation,current,usedLower,usedGeneration,joined>>
BeginClose ==
  /\ state="Open" /\ Next /\ event'="BeginClose" /\ last'="close"
  /\ UNCHANGED <<lower,generation,current,usedLower,usedGeneration,joined>>
CloseFailed ==
  /\ state="Closing" /\ Next /\ event'="CloseFailed" /\ last'="close_failed"
  /\ UNCHANGED <<lower,generation,current,usedLower,usedGeneration,joined>>
Join ==
  /\ state="Closing"
  /\ \E receipt \in 1..2:
       /\ receipt=lower /\ joined'=receipt
       /\ Next /\ event'="Join"
  /\ lower'=0 /\ last'="join"
  /\ UNCHANGED <<generation,current,usedLower,usedGeneration>>
SafetyNext ==
  /\ (Publish \/ Refuse \/ Reload \/ Pull \/ PullJoined \/ DiscardActivity \/ BeginClose \/ CloseFailed \/ Join)
  /\ priorState'=state /\ priorLower'=lower /\ priorGeneration'=generation
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
ProviderPin == (state \in {"Open","Pulling","Closing"})=(lower#0)
ExactPull == last="pull" => priorState="Open" /\ usedLower=priorLower /\ usedGeneration=priorGeneration
ExactJoin == last="join" => priorState="Closing" /\ joined=priorLower /\ joined#0
FailureRetains == last="close_failed" => lower=priorLower /\ generation=priorGeneration
ActivityRetainsPull == last="activity" => state="Pulling" /\ lower=priorLower /\ generation=priorGeneration
====
