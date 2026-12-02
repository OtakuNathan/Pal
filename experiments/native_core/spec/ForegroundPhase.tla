\* GENERATED from foreground_phase.inc -- DO NOT EDIT
\* Extend ForegroundPhase in a separate module for business properties.
---- MODULE ForegroundPhase ----

VARIABLES state, event

States == {"Waiting", "Granted", "Driving", "Returned", "Withdrawn"}
Events == {"Grant", "Take", "Return", "Withdraw"}
AllowedTerminals == {"Returned", "Withdrawn"}

Init == state = "Waiting" /\ event = "NONE"

Next ==
  \/ /\ state = "Waiting" /\ state' = "Granted" /\ event' = "Grant"
  \/ /\ state = "Waiting" /\ state' = "Withdrawn" /\ event' = "Withdraw"
  \/ /\ state = "Granted" /\ state' = "Driving" /\ event' = "Take"
  \/ /\ state = "Driving" /\ state' = "Returned" /\ event' = "Return"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
