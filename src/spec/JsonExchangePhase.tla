\* GENERATED from json_exchange_phase.inc -- DO NOT EDIT
\* Extend JsonExchangePhase in a separate module for business properties.
---- MODULE JsonExchangePhase ----

VARIABLES state, event

States == {"WaitingHead", "Receiving", "Rejecting", "Joined", "Unresolved"}
Events == {"Head", "Reject", "Join", "Unresolved"}
AllowedTerminals == {"Joined", "Unresolved"}

Init == state = "WaitingHead" /\ event = "NONE"

Next ==
  \/ /\ state = "WaitingHead" /\ state' = "Receiving" /\ event' = "Head"
  \/ /\ state = "WaitingHead" /\ state' = "Rejecting" /\ event' = "Reject"
  \/ /\ state = "Receiving" /\ state' = "Rejecting" /\ event' = "Reject"
  \/ /\ state = "WaitingHead" /\ state' = "Joined" /\ event' = "Join"
  \/ /\ state = "Receiving" /\ state' = "Joined" /\ event' = "Join"
  \/ /\ state = "Rejecting" /\ state' = "Joined" /\ event' = "Join"
  \/ /\ state = "WaitingHead" /\ state' = "Unresolved" /\ event' = "Unresolved"
  \/ /\ state = "Receiving" /\ state' = "Unresolved" /\ event' = "Unresolved"
  \/ /\ state = "Rejecting" /\ state' = "Unresolved" /\ event' = "Unresolved"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
