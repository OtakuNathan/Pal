---- MODULE HumanControlPanelSafety ----
EXTENDS PendingControlPhase, Naturals
\* The generated PendingControl relation owns the one-use permit. A
\* panel button is only a typed, previously issued human Control route.
\* No external handler or command argument can be constructed by the edge.
PanelActions == {"status","interrupt","model","think","refresh","log","compact","reset_open","review_open","cache_policy"}
Families == {"model","panel"}
Peers == {1,2}
Inputs == [source: {"human","nonhuman"}, kind: Families, scope: Peers,
           revision: {1,2}, choice: {1,2}]
EmptyInput == [source |-> "none", kind |-> "none", scope |-> 0, revision |-> 0, choice |-> 0]
VARIABLES family, scope, revision, choice, action, generation, issuedGeneration,
          mounted, expired, admitted, observed, published, joinedMount
vars == <<state,event,family,scope,revision,choice,action,generation,issuedGeneration,
          mounted,expired,admitted,observed,published,joinedMount>>
PanelInit ==
  /\ Init /\ family="none" /\ scope=0 /\ revision=0 /\ choice=0 /\ action="none"
  /\ generation=1 /\ issuedGeneration=0 /\ mounted=TRUE /\ expired=FALSE
  /\ admitted=FALSE /\ observed=EmptyInput /\ published="none" /\ joinedMount=FALSE
Publish ==
  /\ Next /\ event'="PublishWaiting"
  /\ family' \in Families /\ scope' \in Peers /\ revision' \in {1,2} /\ choice' \in {1,2}
  /\ action' \in (IF family'="panel" THEN PanelActions ELSE {"model_level"})
  /\ issuedGeneration'=generation
  /\ UNCHANGED <<generation,mounted,expired,admitted,observed,published,joinedMount>>
ChangeCatalogue ==
  /\ state="Waiting" /\ generation=1 /\ generation'=2
  /\ UNCHANGED <<state,event,family,scope,revision,choice,action,issuedGeneration,
               mounted,expired,admitted,observed,published,joinedMount>>
ChangeMount ==
  /\ state \in {"Waiting","ExecutingGeneric"} /\ mounted'=~mounted
  /\ UNCHANGED <<state,event,family,scope,revision,choice,action,generation,issuedGeneration,
               expired,admitted,observed,published,joinedMount>>
MarkExpired ==
  /\ state="Waiting" /\ expired=FALSE /\ expired'=TRUE
  /\ UNCHANGED <<state,event,family,scope,revision,choice,action,generation,issuedGeneration,
               mounted,admitted,observed,published,joinedMount>>
BeginPanel ==
  /\ Next /\ event'="BeginGeneric"
  /\ \E input \in Inputs:
     /\ input.source="human" /\ input.kind="panel" /\ input.kind=family
     /\ input.scope=scope /\ input.revision=revision /\ input.choice=choice
     /\ issuedGeneration=generation /\ ~expired
     /\ observed'=input
  /\ admitted'=TRUE
  /\ UNCHANGED <<family,scope,revision,choice,action,generation,issuedGeneration,mounted,
               expired,published,joinedMount>>
RetireClaim ==
  /\ state="ExecutingGeneric" /\ Next /\ event'="Remove"
  /\ joinedMount'=mounted
  /\ published'=IF mounted /\ action \in PanelActions THEN action ELSE "none"
  /\ UNCHANGED <<family,scope,revision,choice,action,generation,issuedGeneration,
               mounted,expired,admitted,observed>>
Cancel ==
  /\ state="Waiting" /\ Next /\ event' \in {"Remove","Expire"}
  /\ (event'="Expire" => expired)
  /\ UNCHANGED <<family,scope,revision,choice,action,generation,issuedGeneration,
               mounted,expired,admitted,observed,published,joinedMount>>
PanelNext == Publish \/ ChangeCatalogue \/ ChangeMount \/ MarkExpired \/ BeginPanel \/ RetireClaim \/ Cancel
PanelSpec == PanelInit /\ [][PanelNext]_vars
ExactHuman == admitted => observed.source="human"
ExactFamily == admitted => observed.kind="panel" /\ family="panel"
ExactScope == admitted => observed.scope=scope
ExactRevision == admitted => observed.revision=revision /\ observed.choice=choice
ExactGeneration == admitted => generation=issuedGeneration
NotExpired == admitted => ~expired
ExactPublishedRoute == published#"none" => joinedMount /\ published=action /\ published \in PanelActions
ConsumedBeforeDispatch == published#"none" => admitted /\ state="Retired"
====
