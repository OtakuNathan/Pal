\* GENERATED from cache_notice_phase.inc -- DO NOT EDIT
\* Extend CacheNoticePhase in a separate module for business properties.
---- MODULE CacheNoticePhase ----

VARIABLES state, event

States == {"Armed", "Due", "Delivering", "Visible", "RetiringDelivery", "WithdrawalNeeded", "Withdrawing", "Closed"}
Events == {"NoticeDue", "Retry", "Deliver", "Delivered", "DeliveryAbsent", "DeliveryUncertain", "Retire", "Claim", "Withdraw", "Withdrawn", "ChannelOwned", "WithdrawalUnconfirmed"}
AllowedTerminals == {"Closed"}

Init == state = "Armed" /\ event = "NONE"

Next ==
  \/ /\ state = "Armed" /\ state' = "Due" /\ event' = "NoticeDue"
  \/ /\ state = "Armed" /\ state' = "Closed" /\ event' = "Retire"
  \/ /\ state = "Due" /\ state' = "Armed" /\ event' = "Retry"
  \/ /\ state = "Due" /\ state' = "Delivering" /\ event' = "Deliver"
  \/ /\ state = "Due" /\ state' = "Closed" /\ event' = "Retire"
  \/ /\ state = "Delivering" /\ state' = "Visible" /\ event' = "Delivered"
  \/ /\ state = "Delivering" /\ state' = "Closed" /\ event' = "DeliveryAbsent"
  \/ /\ state = "Delivering" /\ state' = "WithdrawalNeeded" /\ event' = "DeliveryUncertain"
  \/ /\ state = "Delivering" /\ state' = "RetiringDelivery" /\ event' = "Retire"
  \/ /\ state = "Visible" /\ state' = "WithdrawalNeeded" /\ event' = "Retire"
  \/ /\ state = "Visible" /\ state' = "WithdrawalNeeded" /\ event' = "Claim"
  \/ /\ state = "RetiringDelivery" /\ state' = "WithdrawalNeeded" /\ event' = "Delivered"
  \/ /\ state = "RetiringDelivery" /\ state' = "Closed" /\ event' = "DeliveryAbsent"
  \/ /\ state = "RetiringDelivery" /\ state' = "WithdrawalNeeded" /\ event' = "DeliveryUncertain"
  \/ /\ state = "WithdrawalNeeded" /\ state' = "Withdrawing" /\ event' = "Withdraw"
  \/ /\ state = "Withdrawing" /\ state' = "Closed" /\ event' = "Withdrawn"
  \/ /\ state = "Withdrawing" /\ state' = "Closed" /\ event' = "ChannelOwned"
  \/ /\ state = "Withdrawing" /\ state' = "Closed" /\ event' = "WithdrawalUnconfirmed"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
