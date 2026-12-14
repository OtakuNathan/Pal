\* GENERATED from delivery_claim_phase.inc -- DO NOT EDIT
\* Extend ChannelDeliveryClaimPhase in a separate module for business properties.
---- MODULE ChannelDeliveryClaimPhase ----

VARIABLES state, event

States == {"Idle", "InFlight"}
Events == {"Claim", "Accept", "Retain", "Retry"}
AllowedTerminals == {}

Init == state = "Idle" /\ event = "NONE"

Next ==
  \/ /\ state = "Idle" /\ state' = "InFlight" /\ event' = "Claim"
  \/ /\ state = "InFlight" /\ state' = "Idle" /\ event' = "Accept"
  \/ /\ state = "InFlight" /\ state' = "Idle" /\ event' = "Retain"
  \/ /\ state = "InFlight" /\ state' = "Idle" /\ event' = "Retry"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
