\* GENERATED from keepalive_account_phase.inc -- DO NOT EDIT
\* Extend ModelKeepaliveAccountPhase in a separate module for business properties.
---- MODULE ModelKeepaliveAccountPhase ----

VARIABLES state, event

States == {"Idle", "Renewing", "Claimed", "Stopped", "Detached", "Consumed"}
Events == {"Begin", "Renew", "Fail", "Claim", "Detach", "JoinDetached", "Consume"}
AllowedTerminals == {"Stopped", "Consumed"}

Init == state = "Idle" /\ event = "NONE"

Next ==
  \/ /\ state = "Idle" /\ state' = "Renewing" /\ event' = "Begin"
  \/ /\ state = "Renewing" /\ state' = "Idle" /\ event' = "Renew"
  \/ /\ state = "Renewing" /\ state' = "Stopped" /\ event' = "Fail"
  \/ /\ state = "Idle" /\ state' = "Claimed" /\ event' = "Claim"
  \/ /\ state = "Renewing" /\ state' = "Detached" /\ event' = "Detach"
  \/ /\ state = "Detached" /\ state' = "Consumed" /\ event' = "JoinDetached"
  \/ /\ state = "Claimed" /\ state' = "Consumed" /\ event' = "Consume"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
