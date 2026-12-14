---- MODULE ModelKeepaliveAccountSafety ----
EXTENDS ModelKeepaliveAccountPhase, Naturals
VARIABLES warm, fresh, affordable, exact, receiptExact, validUsage, renewals, pending, current, claimed, consumed, consumedHot, credit
vars == <<state,event,warm,fresh,affordable,exact,receiptExact,validUsage,renewals,pending,current,claimed,consumed,consumedHot,credit>>
SafetyInit == Init /\ warm \in BOOLEAN /\ fresh \in BOOLEAN /\ affordable \in BOOLEAN /\ exact \in BOOLEAN /\ receiptExact \in BOOLEAN
              /\ validUsage \in BOOLEAN /\ renewals=0 /\ pending=FALSE /\ current=TRUE
              /\ claimed=FALSE /\ consumed=FALSE /\ consumedHot=FALSE /\ credit=FALSE
Begin == /\ Next /\ event'="Begin" /\ current /\ warm /\ affordable /\ exact /\ ~pending
         /\ pending'=TRUE /\ credit'=FALSE
         /\ UNCHANGED <<warm,fresh,affordable,exact,receiptExact,validUsage,renewals,current,claimed,consumed,consumedHot>>
Renew == /\ Next /\ event'="Renew" /\ current /\ pending /\ receiptExact /\ validUsage /\ fresh
         /\ warm'=TRUE /\ renewals<2 /\ renewals'=renewals+1 /\ pending'=FALSE /\ credit'=TRUE
         /\ affordable' \in BOOLEAN
         /\ UNCHANGED <<fresh,exact,receiptExact,validUsage,current,claimed,consumed,consumedHot>>
Fail == /\ Next /\ event'="Fail" /\ pending /\ receiptExact
        /\ pending'=FALSE /\ credit'=FALSE
        /\ UNCHANGED <<warm,fresh,affordable,exact,receiptExact,validUsage,renewals,current,claimed,consumed,consumedHot>>
Claim == /\ Next /\ event'="Claim" /\ current /\ warm /\ ~affordable /\ renewals>0 /\ exact
         /\ claimed'=TRUE /\ credit'=FALSE
         /\ UNCHANGED <<warm,fresh,affordable,exact,receiptExact,validUsage,renewals,pending,current,consumed,consumedHot>>
Detach == /\ Next /\ event'="Detach" /\ pending /\ current
          /\ current'=FALSE /\ credit'=FALSE
          /\ UNCHANGED <<warm,fresh,affordable,exact,receiptExact,validUsage,renewals,pending,claimed,consumed,consumedHot>>
DetachedJoin == /\ Next /\ event'="JoinDetached" /\ pending /\ ~current /\ receiptExact
                /\ pending'=FALSE /\ credit'=FALSE
                /\ UNCHANGED <<warm,fresh,affordable,exact,receiptExact,validUsage,renewals,current,claimed,consumed,consumedHot>>
Consume == /\ Next /\ event'="Consume" /\ claimed /\ current /\ warm /\ exact
           /\ consumed'=TRUE /\ consumedHot'=warm /\ credit'=FALSE
           /\ UNCHANGED <<warm,fresh,affordable,exact,receiptExact,validUsage,renewals,pending,current,claimed>>
Expire == /\ warm /\ warm'=FALSE /\ credit'=FALSE
          /\ UNCHANGED <<state,event,fresh,affordable,exact,receiptExact,validUsage,renewals,pending,current,claimed,consumed,consumedHot>>
SafetyNext == Begin \/ Renew \/ Fail \/ Claim \/ Detach \/ DetachedJoin \/ Consume \/ Expire
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
PaidAdmission == pending /\ current => affordable /\ exact
RenewalExact == credit => current /\ receiptExact /\ validUsage /\ fresh /\ warm /\ renewals>0
HotClaim == claimed => renewals>0 /\ ~affordable /\ exact
NoDetachedCredit == ~current => ~credit
ExactConsume == consumed => claimed /\ current /\ exact /\ consumedHot
NoDuplicateCharge == pending = (state \in {"Renewing","Detached"})
====
