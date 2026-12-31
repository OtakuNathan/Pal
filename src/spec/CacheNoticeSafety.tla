---- MODULE CacheNoticeSafety ----
EXTENDS CacheNoticePhase, Naturals

VARIABLES noticeTimer, expiryTimer, delivery, withdrawal, retired, claims, joined, unconfirmed
vars == <<state,event,noticeTimer,expiryTimer,delivery,withdrawal,retired,claims,joined,unconfirmed>>

SafetyInit ==
  /\ Init /\ noticeTimer = TRUE /\ expiryTimer = TRUE
  /\ delivery = FALSE /\ withdrawal = FALSE /\ retired = FALSE
  /\ claims = 0 /\ joined = FALSE /\ unconfirmed = FALSE

NoticeDue ==
  /\ noticeTimer /\ ~retired
  /\ Next /\ event' = "NoticeDue"
  /\ noticeTimer' = FALSE
  /\ UNCHANGED <<expiryTimer,delivery,withdrawal,retired,claims,joined,unconfirmed>>

Retry ==
  /\ ~noticeTimer /\ ~retired
  /\ Next /\ event' = "Retry"
  /\ noticeTimer' = TRUE
  /\ UNCHANGED <<expiryTimer,delivery,withdrawal,retired,claims,joined,unconfirmed>>

Deliver ==
  /\ ~retired /\ ~delivery
  /\ Next /\ event' = "Deliver"
  /\ delivery' = TRUE
  /\ UNCHANGED <<noticeTimer,expiryTimer,withdrawal,retired,claims,joined,unconfirmed>>

DeliveryReceipt ==
  /\ delivery /\ Next
  /\ event' \in {"Delivered","DeliveryAbsent","DeliveryUncertain"}
  /\ delivery' = FALSE
  /\ retired' = (retired \/ event' # "Delivered")
  /\ UNCHANGED <<noticeTimer,expiryTimer,withdrawal,claims,joined,unconfirmed>>

Retire ==
  /\ ~retired /\ Next /\ event' = "Retire"
  /\ retired' = TRUE
  /\ UNCHANGED <<noticeTimer,expiryTimer,delivery,withdrawal,claims,joined,unconfirmed>>

RetireByTimer(which) ==
  /\ ~retired /\ Next /\ event' = "Retire"
  /\ IF which = "notice" THEN
       /\ noticeTimer /\ noticeTimer' = FALSE /\ UNCHANGED expiryTimer
     ELSE
       /\ expiryTimer /\ expiryTimer' = FALSE /\ UNCHANGED noticeTimer
  /\ retired' = TRUE
  /\ UNCHANGED <<delivery,withdrawal,claims,joined,unconfirmed>>

JoinRetiredTimer(which) ==
  /\ retired
  /\ IF which = "notice" THEN
       /\ noticeTimer /\ noticeTimer' = FALSE /\ UNCHANGED expiryTimer
     ELSE
       /\ expiryTimer /\ expiryTimer' = FALSE /\ UNCHANGED noticeTimer
  /\ UNCHANGED <<state,event,delivery,withdrawal,retired,claims,joined,unconfirmed>>

Claim ==
  /\ ~retired /\ Next /\ event' = "Claim"
  /\ claims' = claims + 1 /\ retired' = TRUE
  /\ UNCHANGED <<noticeTimer,expiryTimer,delivery,withdrawal,joined,unconfirmed>>

Withdraw ==
  /\ retired /\ ~withdrawal /\ Next /\ event' = "Withdraw"
  /\ withdrawal' = TRUE
  /\ UNCHANGED <<noticeTimer,expiryTimer,delivery,retired,claims,joined,unconfirmed>>

WithdrawalReceipt ==
  /\ withdrawal /\ Next /\ event' \in {"Withdrawn","ChannelOwned","WithdrawalUnconfirmed"}
  /\ withdrawal' = FALSE
  /\ unconfirmed' = (event' = "WithdrawalUnconfirmed")
  /\ UNCHANGED <<noticeTimer,expiryTimer,delivery,retired,claims,joined>>

Join ==
  /\ ~joined /\ state = "Closed"
  /\ ~noticeTimer /\ ~expiryTimer /\ ~delivery /\ ~withdrawal
  /\ joined' = TRUE
  /\ UNCHANGED <<state,event,noticeTimer,expiryTimer,delivery,withdrawal,retired,claims,unconfirmed>>

SafetyNext ==
  \/ NoticeDue \/ Retry \/ Deliver \/ DeliveryReceipt \/ Retire
  \/ \E which \in {"notice","expiry"} : RetireByTimer(which) \/ JoinRetiredTimer(which)
  \/ Claim \/ Withdraw \/ WithdrawalReceipt \/ Join

SafetySpec == SafetyInit /\ [][SafetyNext]_vars

SafetyType == TypeOK /\ noticeTimer \in BOOLEAN /\ expiryTimer \in BOOLEAN
  /\ delivery \in BOOLEAN /\ withdrawal \in BOOLEAN /\ retired \in BOOLEAN
  /\ joined \in BOOLEAN /\ unconfirmed \in BOOLEAN /\ claims \in Nat
RetirementCoherence == retired = (state \in {"RetiringDelivery","WithdrawalNeeded","Withdrawing","Closed"})
DeliveryOwnership == delivery = (state \in {"Delivering","RetiringDelivery"})
WithdrawalOwnership == withdrawal = (state = "Withdrawing")
TimerOwnership == ~retired => (expiryTimer /\ noticeTimer = (state = "Armed"))
OneClaim == claims <= 1 /\ (claims = 1 => retired)
JoinAfterReceipts == joined => (state = "Closed" /\ ~noticeTimer /\ ~expiryTimer /\ ~delivery /\ ~withdrawal)
UnconfirmedRetained == unconfirmed => (retired /\ state = "Closed")
====
