\* GENERATED from http_bridge_pull.inc -- DO NOT EDIT
\* Extend HttpBridgePull in a separate module for business properties.
---- MODULE HttpBridgePull ----

VARIABLES state, event

States == {"Empty", "Waiting", "Pulling", "Draining", "Ready", "Stored"}
Events == {"Wait", "Borrow", "Publish", "Suppress", "Discard", "Take"}
AllowedTerminals == {}

Init == state = "Empty" /\ event = "NONE"

Next ==
  \/ /\ state = "Empty" /\ state' = "Waiting" /\ event' = "Wait"
  \/ /\ state = "Draining" /\ state' = "Pulling" /\ event' = "Wait"
  \/ /\ state = "Stored" /\ state' = "Ready" /\ event' = "Wait"
  \/ /\ state = "Waiting" /\ state' = "Pulling" /\ event' = "Borrow"
  \/ /\ state = "Empty" /\ state' = "Draining" /\ event' = "Borrow"
  \/ /\ state = "Pulling" /\ state' = "Ready" /\ event' = "Publish"
  \/ /\ state = "Draining" /\ state' = "Stored" /\ event' = "Publish"
  \/ /\ state = "Waiting" /\ state' = "Ready" /\ event' = "Publish"
  \/ /\ state = "Empty" /\ state' = "Stored" /\ event' = "Publish"
  \/ /\ state = "Pulling" /\ state' = "Waiting" /\ event' = "Suppress"
  \/ /\ state = "Draining" /\ state' = "Empty" /\ event' = "Suppress"
  \/ /\ state = "Ready" /\ state' = "Waiting" /\ event' = "Discard"
  \/ /\ state = "Stored" /\ state' = "Empty" /\ event' = "Discard"
  \/ /\ state = "Ready" /\ state' = "Empty" /\ event' = "Take"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
