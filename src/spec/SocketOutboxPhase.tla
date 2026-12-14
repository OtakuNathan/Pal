\* GENERATED from socket_outbox_phase.inc -- DO NOT EDIT
\* Extend SocketOutboxPhase in a separate module for business properties.
---- MODULE SocketOutboxPhase ----

VARIABLES state, event

States == {"Fresh", "Idle", "Writing", "Delivered", "Failed", "Closing", "Closed"}
Events == {"Start", "Accept", "Deliver", "Fail", "Take", "Close", "Joined"}
AllowedTerminals == {"Closed"}

Init == state = "Fresh" /\ event = "NONE"

Next ==
  \/ /\ state = "Fresh" /\ state' = "Idle" /\ event' = "Start"
  \/ /\ state = "Fresh" /\ state' = "Failed" /\ event' = "Fail"
  \/ /\ state = "Idle" /\ state' = "Writing" /\ event' = "Accept"
  \/ /\ state = "Writing" /\ state' = "Delivered" /\ event' = "Deliver"
  \/ /\ state = "Writing" /\ state' = "Failed" /\ event' = "Fail"
  \/ /\ state = "Delivered" /\ state' = "Idle" /\ event' = "Take"
  \/ /\ state = "Fresh" /\ state' = "Closing" /\ event' = "Close"
  \/ /\ state = "Idle" /\ state' = "Closing" /\ event' = "Close"
  \/ /\ state = "Writing" /\ state' = "Closing" /\ event' = "Close"
  \/ /\ state = "Delivered" /\ state' = "Closing" /\ event' = "Close"
  \/ /\ state = "Failed" /\ state' = "Closing" /\ event' = "Close"
  \/ /\ state = "Closing" /\ state' = "Closed" /\ event' = "Joined"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
