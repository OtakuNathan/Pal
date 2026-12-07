---- MODULE ModelGenerationCallSafety ----
EXTENDS ModelGenerationCallPhase, Naturals
VARIABLES generation, pinned, permitted, started, refreshes, observed,
          joined, accounted, success, usedCall, usedGeneration, proof
vars == <<state,event,generation,pinned,permitted,started,refreshes,observed,
          joined,accounted,success,usedCall,usedGeneration,proof>>

SafetyInit ==
  /\ Init /\ generation=1 /\ pinned=1 /\ permitted \in BOOLEAN
  /\ started=0 /\ refreshes=0 /\ observed=FALSE /\ joined=FALSE
  /\ accounted=0 /\ success=FALSE /\ usedCall=0 /\ usedGeneration=0 /\ proof=FALSE

CatalogueChange ==
  /\ generation=1 /\ generation'=2
  /\ UNCHANGED <<state,event,pinned,permitted,started,refreshes,observed,joined,
                 accounted,success,usedCall,usedGeneration,proof>>

ObserveSubmission ==
  /\ state \in {"Active","Invoking","Resumed","ResumedInvoking"} /\ ~observed /\ observed'=TRUE
  /\ UNCHANGED <<state,event,generation,pinned,permitted,started,refreshes,joined,
                 accounted,success,usedCall,usedGeneration,proof>>

Claim ==
  /\ Next /\ event'="Start"
  /\ generation=pinned /\ started'=started+1
  /\ UNCHANGED <<generation,pinned,permitted,refreshes,observed,joined,
                 accounted,success,usedCall,usedGeneration,proof>>

Refresh ==
  /\ Next /\ event'="Refresh"
  /\ permitted /\ ~observed
  /\ \E stale \in BOOLEAN : /\ stale /\ proof'=stale
  /\ refreshes'=refreshes+1
  /\ UNCHANGED <<generation,pinned,permitted,started,observed,joined,
                 accounted,success,usedCall,usedGeneration>>

Reopen ==
  /\ Next /\ event'="Reopen" /\ generation>pinned
  /\ pinned'=generation
  /\ UNCHANGED <<generation,permitted,started,refreshes,observed,joined,
                 accounted,success,usedCall,usedGeneration,proof>>

Join ==
  /\ state \in {"Invoking","ResumedInvoking"} /\ ~joined
  /\ joined'=TRUE /\ observed'=TRUE
  /\ UNCHANGED <<state,event,generation,pinned,permitted,started,refreshes,
                 accounted,success,usedCall,usedGeneration,proof>>

Succeed ==
  /\ Next /\ event'="Finish" /\ state \in {"Invoking","ResumedInvoking"}
  /\ joined
  /\ usedCall' \in 1..2 /\ usedGeneration' \in 1..2
  /\ usedCall'=1 /\ usedGeneration'=pinned
  /\ accounted'=accounted+1 /\ success'=TRUE
  /\ UNCHANGED <<generation,pinned,permitted,started,refreshes,observed,joined,proof>>

Fail ==
  /\ Next /\ event'="Finish"
  /\ accounted'=accounted+1
  /\ UNCHANGED <<generation,pinned,permitted,started,refreshes,observed,joined,
                 success,usedCall,usedGeneration,proof>>

Retire ==
  /\ Next /\ event'="Retire"
  /\ UNCHANGED <<generation,pinned,permitted,started,refreshes,observed,joined,
                 accounted,success,usedCall,usedGeneration,proof>>

SafetyNext == CatalogueChange \/ ObserveSubmission \/ Claim \/ Refresh \/ Reopen \/ Join \/ Succeed \/ Fail \/ Retire
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
OneInvocation == started<=1
OneRefresh == refreshes<=1
RefreshAuthorized == refreshes>0 => permitted /\ proof
RefreshBeforeInvocation == state="Refreshing" => started=0
NoRefreshAfterObservation == event="Refresh" => ~observed
OneSettlement == accounted<=1
SuccessJoined == success => joined /\ started=1 /\ accounted=1
ExactCall == success => usedCall=1 /\ usedGeneration=pinned
====
