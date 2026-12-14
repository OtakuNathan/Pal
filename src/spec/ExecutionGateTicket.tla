\* GENERATED from lifecycle_ticket_phase.inc -- DO NOT EDIT
\* Extend ExecutionGateTicket in a separate module for business properties.
---- MODULE ExecutionGateTicket ----

VARIABLES state, event

States == {"Queued", "Granted", "Released", "Refused"}
Events == {"Grant", "Release", "Refuse"}
AllowedTerminals == {"Released", "Refused"}

Init == state = "Queued" /\ event = "NONE"

Next ==
  \/ /\ state = "Queued" /\ state' = "Granted" /\ event' = "Grant"
  \/ /\ state = "Queued" /\ state' = "Refused" /\ event' = "Refuse"
  \/ /\ state = "Granted" /\ state' = "Released" /\ event' = "Release"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
