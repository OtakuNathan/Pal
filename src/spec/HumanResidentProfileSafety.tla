---- MODULE HumanResidentProfileSafety ----
EXTENDS HumanResidentControlPhase, Naturals
\* Receipt/epoch guards for the additional Identity and Compact continuations.
\* The generated relation, not this guard model, owns the lifecycle.
VARIABLES operation, ticket, expected, claimed, serial, valid, epoch, recipeEpoch, closing, last, priorEpoch
Limit == 2
vars == <<state,event,operation,ticket,expected,claimed,serial,valid,epoch,recipeEpoch,closing,last,priorEpoch>>
SafetyInit ==
  /\ Init /\ operation="none" /\ ticket=0 /\ expected=0 /\ claimed=0
  /\ serial=1 /\ valid=FALSE /\ epoch=1 /\ recipeEpoch=1 /\ closing=FALSE /\ last="init" /\ priorEpoch=1
Start ==
  /\ ~closing /\ Next /\ event'="ProfileQuery" /\ serial<=Limit
  /\ operation' \in {"compact","handoff"} /\ ticket'=serial /\ expected'=serial /\ serial'=serial+1
  /\ valid'=FALSE /\ claimed'=0 /\ last'="start"
  /\ UNCHANGED <<epoch,recipeEpoch,closing>>
Join ==
  /\ state="Profile" /\ ticket#0 /\ \E observed \in 1..Limit: observed=ticket /\ claimed'=observed
  /\ ticket'=0 /\ valid' \in BOOLEAN /\ last'="join"
  /\ UNCHANGED <<state,event,operation,expected,serial,epoch,recipeEpoch,closing>>
Proceed ==
  /\ state="Profile" /\ ticket=0 /\ valid /\ claimed=expected
  /\ Next /\ event'=(IF operation="handoff" THEN "ProfileConfirm" ELSE "ProfileCompact")
  /\ last'="proceed"
  /\ UNCHANGED <<operation,ticket,expected,claimed,serial,valid,epoch,recipeEpoch,closing>>
RejectProfile ==
  /\ state="Profile" /\ ticket=0 /\ ~valid /\ Next /\ event'="Finish"
  /\ operation'="none" /\ last'="profile-refused"
  /\ UNCHANGED <<ticket,expected,claimed,serial,valid,epoch,recipeEpoch,closing>>
Commit ==
  /\ state \in {"Compact","Confirm"} /\ Next /\ event' \in {"CompactCommitted","SelectionCommitted"}
  /\ epoch'=epoch+1 /\ last'="commit"
  /\ UNCHANGED <<operation,ticket,expected,claimed,serial,valid,recipeEpoch,closing>>
FailedCommit ==
  /\ state \in {"Compact","Confirm"} /\ Next /\ event'="Finish"
  /\ operation'="none" /\ recipeEpoch' \in {recipeEpoch,0} /\ last'="commit-refused"
  /\ UNCHANGED <<ticket,expected,claimed,serial,valid,epoch,closing>>
Rebind ==
  /\ state="Rebind" /\ Next /\ event'="Finish"
  /\ recipeEpoch' \in {epoch,0} /\ operation'="none" /\ last'="rebind"
  /\ UNCHANGED <<ticket,expected,claimed,serial,valid,epoch,closing>>
Stop ==
  /\ ~closing /\ state#"Closed" /\ closing'=TRUE /\ last'="stop"
  /\ UNCHANGED <<state,event,operation,ticket,expected,claimed,serial,valid,epoch,recipeEpoch>>
Close ==
  /\ closing /\ ticket=0 /\ Next /\ event'="Close" /\ last'="close"
  /\ UNCHANGED <<operation,ticket,expected,claimed,serial,valid,epoch,recipeEpoch,closing>>
SafetyNext ==
  /\ (Start \/ Join \/ Proceed \/ RejectProfile \/ Commit \/ FailedCommit \/ Rebind \/ Stop \/ Close)
  /\ priorEpoch'=epoch
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
ExactProfileReceipt == last="join" => claimed=expected
ProfileBeforeSubmission == state \in {"Compact","Confirm","Rebind"} => ticket=0 /\ valid /\ claimed=expected
RejectedProfilePreservesEpoch == last="profile-refused" => epoch=priorEpoch
IdleRecipeEpoch == state="Idle" => recipeEpoch \in {epoch,0}
CloseAfterProfileJoin == state="Closed" => ticket=0 /\ operation="none"
NoNewProfileAfterStop == last="start" => ~closing
====
