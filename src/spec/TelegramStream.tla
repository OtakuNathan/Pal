\* GENERATED from telegram_stream.inc -- DO NOT EDIT
\* Extend TelegramStream in a separate module for business properties.
---- MODULE TelegramStream ----

VARIABLES state, event

States == {"Offline", "Streaming", "Pending", "Closed"}
Events == {"Connect", "Offer", "Ack", "Disconnect", "Stop"}
AllowedTerminals == {"Closed"}

Init == state = "Offline" /\ event = "NONE"

Next ==
  \/ /\ state = "Offline" /\ state' = "Streaming" /\ event' = "Connect"
  \/ /\ state = "Streaming" /\ state' = "Pending" /\ event' = "Offer"
  \/ /\ state = "Pending" /\ state' = "Streaming" /\ event' = "Ack"
  \/ /\ state = "Streaming" /\ state' = "Offline" /\ event' = "Disconnect"
  \/ /\ state = "Pending" /\ state' = "Offline" /\ event' = "Disconnect"
  \/ /\ state = "Offline" /\ state' = "Closed" /\ event' = "Stop"
  \/ /\ state = "Streaming" /\ state' = "Closed" /\ event' = "Stop"
  \/ /\ state = "Pending" /\ state' = "Closed" /\ event' = "Stop"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
