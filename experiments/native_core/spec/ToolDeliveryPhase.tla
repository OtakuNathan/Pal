\* GENERATED from tool_delivery_phase.inc -- DO NOT EDIT
\* Extend ToolDeliveryPhase in a separate module for business properties.
---- MODULE ToolDeliveryPhase ----

VARIABLES state, event

States == {"Reserved", "Committing", "Committed", "Refused", "Aborting", "Acknowledging", "Settled"}
Events == {"StartCommit", "StartAbort", "StartAck", "Accept", "Refuse"}
AllowedTerminals == {"Settled"}

Init == state = "Reserved" /\ event = "NONE"

Next ==
  \/ /\ state = "Reserved" /\ state' = "Committing" /\ event' = "StartCommit"
  \/ /\ state = "Reserved" /\ state' = "Aborting" /\ event' = "StartAbort"
  \/ /\ state = "Committing" /\ state' = "Committed" /\ event' = "Accept"
  \/ /\ state = "Committing" /\ state' = "Refused" /\ event' = "Refuse"
  \/ /\ state = "Refused" /\ state' = "Aborting" /\ event' = "StartAbort"
  \/ /\ state = "Committed" /\ state' = "Acknowledging" /\ event' = "StartAck"
  \/ /\ state = "Aborting" /\ state' = "Settled" /\ event' = "Accept"
  \/ /\ state = "Aborting" /\ state' = "Settled" /\ event' = "Refuse"
  \/ /\ state = "Acknowledging" /\ state' = "Settled" /\ event' = "Accept"
  \/ /\ state = "Acknowledging" /\ state' = "Settled" /\ event' = "Refuse"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
