\* GENERATED from shape_stream_phase.inc -- DO NOT EDIT
\* Extend ShapeStreamPhase in a separate module for business properties.
---- MODULE ShapeStreamPhase ----

VARIABLES state, event

States == {"Prepared", "Submitted", "CancelPrepared", "Cancelling", "TerminalStaged", "Joined"}
Events == {"Submit", "Refuse", "Cancel", "Stage", "Retry", "Join"}
AllowedTerminals == {"Joined"}

Init == state = "Prepared" /\ event = "NONE"

Next ==
  \/ /\ state = "Prepared" /\ state' = "Submitted" /\ event' = "Submit"
  \/ /\ state = "Prepared" /\ state' = "Joined" /\ event' = "Refuse"
  \/ /\ state = "Prepared" /\ state' = "CancelPrepared" /\ event' = "Cancel"
  \/ /\ state = "Prepared" /\ state' = "Joined" /\ event' = "Join"
  \/ /\ state = "CancelPrepared" /\ state' = "CancelPrepared" /\ event' = "Cancel"
  \/ /\ state = "CancelPrepared" /\ state' = "Joined" /\ event' = "Join"
  \/ /\ state = "Submitted" /\ state' = "Cancelling" /\ event' = "Cancel"
  \/ /\ state = "Submitted" /\ state' = "TerminalStaged" /\ event' = "Stage"
  \/ /\ state = "Submitted" /\ state' = "Prepared" /\ event' = "Retry"
  \/ /\ state = "TerminalStaged" /\ state' = "Prepared" /\ event' = "Retry"
  \/ /\ state = "Submitted" /\ state' = "Joined" /\ event' = "Join"
  \/ /\ state = "Cancelling" /\ state' = "Cancelling" /\ event' = "Cancel"
  \/ /\ state = "Cancelling" /\ state' = "Joined" /\ event' = "Join"
  \/ /\ state = "TerminalStaged" /\ state' = "Cancelling" /\ event' = "Cancel"
  \/ /\ state = "TerminalStaged" /\ state' = "Joined" /\ event' = "Join"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
