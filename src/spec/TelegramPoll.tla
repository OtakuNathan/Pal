\* GENERATED from telegram_poll.inc -- DO NOT EDIT
\* Extend TelegramPoll in a separate module for business properties.
---- MODULE TelegramPoll ----

VARIABLES state, event

States == {"Ready", "Requesting", "Offering", "Backoff", "Paused", "Confirming", "Lookup", "Download", "Acquiring", "Importing", "Publishing", "Settling", "Closed"}
Events == {"Fetch", "Empty", "Batch", "Enqueued", "Failure", "Wake", "Resolve", "Located", "Downloaded", "Borrow", "Granted", "Imported", "Published", "Settled", "Unsettled", "Rejected", "Pause", "Resume", "Stop", "Flush", "Confirmed", "Unconfirmed"}
AllowedTerminals == {"Closed"}

Init == state = "Ready" /\ event = "NONE"

Next ==
  \/ /\ state = "Ready" /\ state' = "Requesting" /\ event' = "Fetch"
  \/ /\ state = "Requesting" /\ state' = "Ready" /\ event' = "Empty"
  \/ /\ state = "Requesting" /\ state' = "Offering" /\ event' = "Batch"
  \/ /\ state = "Offering" /\ state' = "Lookup" /\ event' = "Resolve"
  \/ /\ state = "Lookup" /\ state' = "Download" /\ event' = "Located"
  \/ /\ state = "Lookup" /\ state' = "Offering" /\ event' = "Rejected"
  \/ /\ state = "Download" /\ state' = "Acquiring" /\ event' = "Borrow"
  \/ /\ state = "Acquiring" /\ state' = "Importing" /\ event' = "Granted"
  \/ /\ state = "Acquiring" /\ state' = "Offering" /\ event' = "Rejected"
  \/ /\ state = "Importing" /\ state' = "Publishing" /\ event' = "Imported"
  \/ /\ state = "Importing" /\ state' = "Offering" /\ event' = "Rejected"
  \/ /\ state = "Publishing" /\ state' = "Settling" /\ event' = "Published"
  \/ /\ state = "Settling" /\ state' = "Offering" /\ event' = "Settled"
  \/ /\ state = "Settling" /\ state' = "Offering" /\ event' = "Unsettled"
  \/ /\ state = "Download" /\ state' = "Offering" /\ event' = "Rejected"
  \/ /\ state = "Download" /\ state' = "Offering" /\ event' = "Downloaded"
  \/ /\ state = "Lookup" /\ state' = "Closed" /\ event' = "Stop"
  \/ /\ state = "Download" /\ state' = "Closed" /\ event' = "Stop"
  \/ /\ state = "Offering" /\ state' = "Ready" /\ event' = "Enqueued"
  \/ /\ state = "Requesting" /\ state' = "Backoff" /\ event' = "Failure"
  \/ /\ state = "Backoff" /\ state' = "Ready" /\ event' = "Wake"
  \/ /\ state = "Ready" /\ state' = "Paused" /\ event' = "Pause"
  \/ /\ state = "Requesting" /\ state' = "Paused" /\ event' = "Pause"
  \/ /\ state = "Backoff" /\ state' = "Paused" /\ event' = "Pause"
  \/ /\ state = "Paused" /\ state' = "Ready" /\ event' = "Resume"
  \/ /\ state = "Paused" /\ state' = "Confirming" /\ event' = "Flush"
  \/ /\ state = "Paused" /\ state' = "Closed" /\ event' = "Stop"
  \/ /\ state = "Ready" /\ state' = "Closed" /\ event' = "Stop"
  \/ /\ state = "Requesting" /\ state' = "Closed" /\ event' = "Stop"
  \/ /\ state = "Offering" /\ state' = "Closed" /\ event' = "Stop"
  \/ /\ state = "Backoff" /\ state' = "Closed" /\ event' = "Stop"
  \/ /\ state = "Ready" /\ state' = "Confirming" /\ event' = "Flush"
  \/ /\ state = "Requesting" /\ state' = "Confirming" /\ event' = "Flush"
  \/ /\ state = "Offering" /\ state' = "Confirming" /\ event' = "Flush"
  \/ /\ state = "Backoff" /\ state' = "Confirming" /\ event' = "Flush"
  \/ /\ state = "Confirming" /\ state' = "Closed" /\ event' = "Confirmed"
  \/ /\ state = "Confirming" /\ state' = "Closed" /\ event' = "Unconfirmed"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
