---- MODULE HumanResidentResetSafety ----
EXTENDS HumanResidentControlPhase, Naturals
\* Human scope and domain reset permit are separate. Profile admission
\* consumes the human permit; the domain permit is joined or discarded.
VARIABLES scope, caller, priorScope, permit, domainPermit, serial, used, claim,
          profileJoined, profileValid, epoch, recipeEpoch, selected, unresolved, stopping, last, before, priorEpoch
Limit == 2
Peers == {1,2}
vars == <<state,event,scope,caller,priorScope,permit,domainPermit,serial,used,claim,
          profileJoined,profileValid,epoch,recipeEpoch,selected,unresolved,stopping,last,before,priorEpoch>>
SafetyInit ==
  /\ Init /\ scope=0 /\ caller=0 /\ priorScope=0 /\ permit=0 /\ domainPermit=0 /\ serial=1
  /\ used=[i \in 1..Limit |-> 0] /\ claim=0 /\ profileJoined=FALSE /\ profileValid=FALSE
  /\ epoch=1 /\ selected \in BOOLEAN /\ recipeEpoch=(IF selected THEN 1 ELSE 0)
  /\ unresolved=FALSE /\ stopping=FALSE /\ last="init" /\ before="Idle" /\ priorEpoch=1
Offer ==
  /\ ~stopping /\ ~unresolved /\ Next /\ event'="ResetOfferQuery"
  /\ scope' \in Peers
  /\ permit'=(IF scope'=scope THEN permit ELSE 0)
  /\ domainPermit'=permit' /\ last'="offer"
  /\ UNCHANGED <<caller,priorScope,serial,used,claim,profileJoined,profileValid,epoch,recipeEpoch,selected,unresolved,stopping>>
Publish ==
  /\ state="ResetOffer" /\ Next /\ event'="Finish"
  /\ (permit#0 \/ serial<=Limit)
  /\ permit'=(IF permit#0 THEN permit ELSE serial)
  /\ serial'=(IF permit#0 THEN serial ELSE serial+1)
  /\ domainPermit'=permit' /\ last'="publish"
  /\ UNCHANGED <<scope,caller,priorScope,used,claim,profileJoined,profileValid,epoch,recipeEpoch,selected,unresolved,stopping>>
OfferRefusal ==
  /\ state="ResetOffer" /\ Next /\ event'="DiscardReset" /\ permit'=0 /\ last'="offer-refused"
  /\ UNCHANGED <<scope,caller,priorScope,domainPermit,serial,used,claim,profileJoined,profileValid,epoch,recipeEpoch,selected,unresolved,stopping>>
Confirm ==
  /\ ~stopping /\ ~unresolved /\ Next /\ event'="ProfileQuery" /\ permit#0
  /\ caller' \in Peers /\ caller'=scope /\ priorScope'=scope
  /\ \E requested \in 1..Limit: requested=permit /\ claim'=requested
  /\ used'=[used EXCEPT ![permit]=@+1] /\ permit'=0
  /\ profileJoined'=FALSE /\ profileValid'=FALSE /\ last'="confirm"
  /\ UNCHANGED <<scope,domainPermit,serial,epoch,recipeEpoch,selected,unresolved,stopping>>
Cancel ==
  /\ ~stopping /\ ~unresolved /\ Next /\ event'="DiscardReset" /\ state="Idle" /\ permit#0
  /\ caller' \in Peers /\ caller' = scope /\ priorScope' = scope
  /\ permit'=0 /\ last'="cancel"
  /\ UNCHANGED <<scope,domainPermit,serial,used,claim,profileJoined,profileValid,epoch,recipeEpoch,selected,unresolved,stopping>>
Profile ==
  /\ state="Profile" /\ ~profileJoined /\ profileJoined'=TRUE /\ profileValid' \in BOOLEAN /\ last'="profile"
  /\ UNCHANGED <<state,event,scope,caller,priorScope,permit,domainPermit,serial,used,claim,epoch,recipeEpoch,selected,unresolved,stopping>>
Proceed ==
  /\ profileJoined /\ profileValid /\ domainPermit=claim
  /\ Next /\ event'="ProfileReset" /\ domainPermit'=0 /\ last'="proceed"
  /\ UNCHANGED <<scope,caller,priorScope,permit,serial,used,claim,profileJoined,profileValid,epoch,recipeEpoch,selected,unresolved,stopping>>
RejectProfile ==
  /\ state="Profile" /\ profileJoined /\ ~profileValid /\ Next /\ event'="DiscardReset" /\ last'="profile-refused"
  /\ UNCHANGED <<scope,caller,priorScope,permit,domainPermit,serial,used,claim,profileJoined,profileValid,epoch,recipeEpoch,selected,unresolved,stopping>>
Discard ==
  /\ state="ResetCleanup" /\ Next /\ event'="Finish" /\ domainPermit'=0 /\ last'="discard"
  /\ UNCHANGED <<scope,caller,priorScope,permit,serial,used,claim,profileJoined,profileValid,epoch,recipeEpoch,selected,unresolved,stopping>>
Commit ==
  /\ Next /\ event'="ResetCommitted" /\ epoch' \in {epoch,epoch+1} /\ last'="commit"
  /\ UNCHANGED <<scope,caller,priorScope,permit,domainPermit,serial,used,claim,profileJoined,profileValid,recipeEpoch,selected,unresolved,stopping>>
Refused ==
  /\ state="Reset" /\ Next /\ event'="Finish" /\ last'="refused"
  /\ epoch' \in {epoch,epoch+1} /\ recipeEpoch'=0 /\ unresolved'=TRUE
  /\ UNCHANGED <<scope,caller,priorScope,permit,domainPermit,serial,used,claim,profileJoined,profileValid,selected,stopping>>
Rebind ==
  /\ state="Rebind" /\ Next /\ event'="Finish"
  /\ recipeEpoch'=(IF selected THEN epoch ELSE 0) /\ last'="rebind"
  /\ UNCHANGED <<scope,caller,priorScope,permit,domainPermit,serial,used,claim,profileJoined,profileValid,epoch,selected,unresolved,stopping>>
Retire ==
  /\ state="Idle" /\ ~stopping /\ scope' \in Peers /\ permit'=0 /\ domainPermit'=0 /\ last'="retire"
  /\ UNCHANGED <<state,event,caller,priorScope,serial,used,claim,profileJoined,profileValid,epoch,recipeEpoch,selected,unresolved,stopping>>
Ordinary ==
  /\ state="Idle" /\ ~stopping /\ ~unresolved /\ selected /\ recipeEpoch=epoch
  /\ permit'=0 /\ domainPermit'=0 /\ last'="ordinary"
  /\ UNCHANGED <<state,event,scope,caller,priorScope,serial,used,claim,profileJoined,profileValid,epoch,recipeEpoch,selected,unresolved,stopping>>
Stop ==
  /\ ~stopping /\ state#"Closed" /\ stopping'=TRUE /\ last'="stop"
  /\ UNCHANGED <<state,event,scope,caller,priorScope,permit,domainPermit,serial,used,claim,profileJoined,profileValid,epoch,recipeEpoch,selected,unresolved>>
Close ==
  /\ stopping /\ Next /\ event'="Close" /\ permit'=0 /\ domainPermit'=0 /\ last'="close"
  /\ UNCHANGED <<scope,caller,priorScope,serial,used,claim,profileJoined,profileValid,epoch,recipeEpoch,selected,unresolved,stopping>>
SafetyNext ==
  /\ (Offer \/ Publish \/ OfferRefusal \/ Confirm \/ Cancel \/ Profile \/ Proceed \/ RejectProfile \/ Discard \/ Commit \/ Refused \/ Rebind \/ Retire \/ Ordinary \/ Stop \/ Close)
  /\ before'=state /\ priorEpoch'=epoch
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
ExactScope == last \in {"confirm","cancel"} => caller=priorScope
OneConfirmation == \A i \in 1..Limit: used[i]<=1
ProfileBeforeReset == state \in {"Reset","Rebind"} => profileJoined /\ profileValid /\ domainPermit=0
RejectedProfilePreservesEpoch == last="profile-refused" => epoch=priorEpoch
IdleRecipe == state="Idle" => recipeEpoch \in {epoch,0}
NoOrdinaryWithoutModel == last="ordinary" => selected /\ recipeEpoch=epoch /\ ~unresolved /\ before="Idle"
UnresolvedCannotClaimRecipe == unresolved => recipeEpoch=0
CloseAfterJoin == state="Closed" => domainPermit=0 /\ before="Idle"
====
