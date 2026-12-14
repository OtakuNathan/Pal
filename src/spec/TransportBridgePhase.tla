\* GENERATED from transport_bridge_phase.inc -- DO NOT EDIT
\* Extend TransportBridgePhase in a separate module for business properties.
---- MODULE TransportBridgePhase ----

VARIABLES state, event

States == {"Fresh", "Open", "Closing", "Joined"}
Events == {"Attach", "Refuse", "Stop", "Closed"}
AllowedTerminals == {"Joined"}

Init == state = "Fresh" /\ event = "NONE"

Next ==
  \/ /\ state = "Fresh" /\ state' = "Open" /\ event' = "Attach"
  \/ /\ state = "Fresh" /\ state' = "Joined" /\ event' = "Refuse"
  \/ /\ state = "Fresh" /\ state' = "Joined" /\ event' = "Stop"
  \/ /\ state = "Open" /\ state' = "Closing" /\ event' = "Stop"
  \/ /\ state = "Closing" /\ state' = "Joined" /\ event' = "Closed"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
