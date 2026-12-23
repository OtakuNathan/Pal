\* GENERATED from telegram_host.inc -- DO NOT EDIT
\* Extend TelegramHost in a separate module for business properties.
---- MODULE TelegramHost ----

VARIABLES state, event

States == {"Idle", "Checking", "Mounted", "Closing", "Draining", "Closed"}
Events == {"Open", "Verified", "Rejected", "Close", "Released", "Drain", "Shutdown"}
AllowedTerminals == {"Closed"}

Init == state = "Idle" /\ event = "NONE"

Next ==
  \/ /\ state = "Idle" /\ state' = "Checking" /\ event' = "Open"
  \/ /\ state = "Checking" /\ state' = "Mounted" /\ event' = "Verified"
  \/ /\ state = "Checking" /\ state' = "Idle" /\ event' = "Rejected"
  \/ /\ state = "Mounted" /\ state' = "Closing" /\ event' = "Close"
  \/ /\ state = "Closing" /\ state' = "Idle" /\ event' = "Released"
  \/ /\ state = "Idle" /\ state' = "Draining" /\ event' = "Drain"
  \/ /\ state = "Draining" /\ state' = "Closed" /\ event' = "Shutdown"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
