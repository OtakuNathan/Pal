---- MODULE MemoryIndexRefreshSafety ----
EXTENDS LocalResidentTextPhase, Naturals
\* Payload/physical-effect guards over the existing generated local lifecycle.
\* One configuration route owns the admitted refresh until its exact receipt;
\* independently selected review work is mutually exclusive on this provider.
VARIABLES refresh, review, permitted, exact, valid, human, receipt, calls, finalized, rootHeld, last
vars == <<state,event,refresh,review,permitted,exact,valid,human,receipt,calls,finalized,rootHeld,last>>
RefreshInit ==
  /\ Init /\ refresh=FALSE /\ review=FALSE /\ permitted=FALSE /\ exact=FALSE
  /\ valid=FALSE /\ human=FALSE /\ receipt=FALSE /\ calls=0
  /\ finalized=FALSE /\ rootHeld=TRUE /\ last="init"
Start ==
  /\ Next /\ event'="Start" /\ last'="start"
  /\ UNCHANGED <<refresh,review,permitted,exact,valid,human,receipt,calls,finalized,rootHeld>>
Observe ==
  /\ state="Serving" /\ ~refresh /\ ~review
  /\ permitted' \in BOOLEAN /\ exact' \in BOOLEAN /\ valid' \in BOOLEAN /\ human' \in BOOLEAN
  /\ last'="observe"
  /\ UNCHANGED <<state,event,refresh,review,receipt,calls,finalized,rootHeld>>
AdmitRefresh ==
  /\ state="Serving" /\ ~refresh /\ ~review /\ permitted /\ exact /\ valid /\ human
  /\ calls<2 /\ refresh'=TRUE /\ receipt'=FALSE /\ calls'=calls+1 /\ last'="admit"
  /\ UNCHANGED <<state,event,review,permitted,exact,valid,human,finalized,rootHeld>>
CompleteRefresh ==
  /\ refresh /\ ~receipt /\ receipt'=TRUE /\ last'="receipt"
  /\ UNCHANGED <<state,event,refresh,review,permitted,exact,valid,human,calls,finalized,rootHeld>>
JoinRefresh ==
  /\ refresh /\ receipt /\ refresh'=FALSE /\ last'="join"
  /\ UNCHANGED <<state,event,review,permitted,exact,valid,human,receipt,calls,finalized,rootHeld>>
BeginReview ==
  /\ state="Serving" /\ ~refresh /\ ~review /\ review'=TRUE /\ last'="review"
  /\ UNCHANGED <<state,event,refresh,permitted,exact,valid,human,receipt,calls,finalized,rootHeld>>
JoinReview ==
  /\ review /\ review'=FALSE /\ last'="review_join"
  /\ UNCHANGED <<state,event,refresh,permitted,exact,valid,human,receipt,calls,finalized,rootHeld>>
ClosePhysical ==
  /\ Next /\ event' \in {"Stop","Close","Joined"} /\ last'="physical"
  /\ UNCHANGED <<refresh,review,permitted,exact,valid,human,receipt,calls,finalized,rootHeld>>
Finalize ==
  /\ state="Closed" /\ ~refresh /\ ~review /\ ~finalized
  /\ finalized'=TRUE /\ rootHeld'=FALSE /\ last'="finalize"
  /\ UNCHANGED <<state,event,refresh,review,permitted,exact,valid,human,receipt,calls>>
RefreshNext == Start \/ Observe \/ AdmitRefresh \/ CompleteRefresh \/ JoinRefresh \/ BeginReview \/ JoinReview \/ ClosePhysical \/ Finalize
RefreshSpec == RefreshInit /\ [][RefreshNext]_vars
AdmittedAuthority == last="admit" => permitted /\ exact /\ valid /\ human
ExclusiveEffects == ~(refresh /\ review)
JoinedReceipt == last="join" => receipt
RootWhileActive == (refresh \/ review) => rootHeld /\ ~finalized
FinalizeAfterAll == finalized => state="Closed" /\ ~refresh /\ ~review
====
