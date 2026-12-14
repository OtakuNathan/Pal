\* GENERATED from http_bridge_cancel.inc -- DO NOT EDIT
\* Extend HttpBridgeCancel in a separate module for business properties.
---- MODULE HttpBridgeCancel ----

VARIABLES state, event

States == {"None", "Requested", "Sent"}
Events == {"Request", "Send"}
AllowedTerminals == {"Sent"}

Init == state = "None" /\ event = "NONE"

Next ==
  \/ /\ state = "None" /\ state' = "Requested" /\ event' = "Request"
  \/ /\ state = "Requested" /\ state' = "Requested" /\ event' = "Request"
  \/ /\ state = "Sent" /\ state' = "Sent" /\ event' = "Request"
  \/ /\ state = "Requested" /\ state' = "Sent" /\ event' = "Send"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
