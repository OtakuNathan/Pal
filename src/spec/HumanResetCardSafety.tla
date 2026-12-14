---- MODULE HumanResetCardSafety ----
EXTENDS HumanResidentControlPhase, Naturals
\* One opaque revision per rendered reset card. A renewal may keep
\* the same textual request/domain ticket but must replace both choices.
VARIABLES scope, serial, card, domain, selected, expected, caller, expectedScope, action, used, last
Peers == {1,2}
Limit == 3
vars == <<state,event,scope,serial,card,domain,selected,expected,caller,expectedScope,action,used,last>>
CardInit ==
  /\ Init /\ scope=0 /\ serial=1 /\ card=0 /\ domain=FALSE
  /\ selected=0 /\ expected=0 /\ caller=0 /\ expectedScope=0 /\ action="none"
  /\ used=[i \in 1..Limit |-> 0] /\ last="init"
Offer ==
  /\ Next /\ event'="ResetOfferQuery" /\ serial<=Limit
  /\ scope' \in Peers /\ card'=0 /\ domain'=TRUE /\ last'="offer"
  /\ UNCHANGED <<serial,selected,expected,caller,expectedScope,action,used>>
Publish ==
  /\ state="ResetOffer" /\ Next /\ event'="Finish"
  /\ card'=serial /\ serial'=serial+1 /\ last'="publish"
  /\ UNCHANGED <<scope,domain,selected,expected,caller,expectedScope,action,used>>
Select ==
  /\ state="Idle" /\ card#0 /\ domain /\ Next
  /\ selected' \in 1..Limit /\ selected'=card /\ expected'=card
  /\ caller' \in Peers /\ caller'=scope /\ expectedScope'=scope
  /\ action' \in {"confirm","cancel"}
  /\ event'=(IF action'="confirm" THEN "ProfileQuery" ELSE "DiscardReset")
  /\ used'=[used EXCEPT ![selected']=@+1] /\ card'=0 /\ last'="select"
  /\ UNCHANGED <<scope,serial,domain>>
Profile ==
  /\ state="Profile" /\ Next /\ event' \in {"ProfileReset","DiscardReset"}
  /\ domain'=(event'="DiscardReset") /\ last'="profile"
  /\ UNCHANGED <<scope,serial,card,selected,expected,caller,expectedScope,action,used>>
Commit ==
  /\ state="Reset" /\ Next /\ event'="ResetCommitted" /\ last'="commit"
  /\ UNCHANGED <<scope,serial,card,domain,selected,expected,caller,expectedScope,action,used>>
Finish ==
  /\ state \in {"ResetCleanup","Rebind"} /\ Next /\ event'="Finish" /\ domain'=FALSE /\ last'="finish"
  /\ UNCHANGED <<scope,serial,card,selected,expected,caller,expectedScope,action,used>>
Retire ==
  /\ state="Idle" /\ card#0 /\ card'=0 /\ domain'=FALSE /\ last'="retire"
  /\ UNCHANGED <<state,event,scope,serial,selected,expected,caller,expectedScope,action,used>>
Close ==
  /\ Next /\ event'="Close" /\ card'=0 /\ domain'=FALSE /\ last'="close"
  /\ UNCHANGED <<scope,serial,selected,expected,caller,expectedScope,action,used>>
CardNext == Offer \/ Publish \/ Select \/ Profile \/ Commit \/ Finish \/ Retire \/ Close
CardSpec == CardInit /\ [][CardNext]_vars
ExactRevision == last="select" => selected=expected
ExactCardScope == last="select" => caller=expectedScope
OneSelection == \A i \in 1..Limit: used[i]<=1
CancelNeverResets == state \in {"Profile","Reset","Rebind"} => action="confirm"
JoinedBeforeReady == (state="Idle" /\ card=0) => ~domain
====
