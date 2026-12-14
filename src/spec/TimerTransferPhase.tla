\* GENERATED from timer_transfer_phase.inc -- DO NOT EDIT
\* Extend TimerTransferPhase in a separate module for business properties.
---- MODULE TimerTransferPhase ----

VARIABLES state, event

States == {"Transferred", "Armed", "Due", "Settled"}
Events == {"Arm", "ReportTerminal", "ReportDue", "TransferCallback", "DiscardCallback"}
AllowedTerminals == {"Settled"}

Init == state = "Transferred" /\ event = "NONE"

Next ==
  \/ /\ state = "Transferred" /\ state' = "Armed" /\ event' = "Arm"
  \/ /\ state = "Transferred" /\ state' = "Settled" /\ event' = "ReportTerminal"
  \/ /\ state = "Armed" /\ state' = "Settled" /\ event' = "ReportTerminal"
  \/ /\ state = "Armed" /\ state' = "Due" /\ event' = "ReportDue"
  \/ /\ state = "Due" /\ state' = "Settled" /\ event' = "TransferCallback"
  \/ /\ state = "Due" /\ state' = "Settled" /\ event' = "DiscardCallback"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
