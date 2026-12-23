\* GENERATED from telegram_journal.inc -- DO NOT EDIT
\* Extend TelegramJournal in a separate module for business properties.
---- MODULE TelegramJournal ----

VARIABLES state, event

States == {"Idle", "Preparing", "Admitting", "Committing", "Closed"}
Events == {"Prepare", "Prepared", "Commit", "Committed", "Stop"}
AllowedTerminals == {"Closed"}

Init == state = "Idle" /\ event = "NONE"

Next ==
  \/ /\ state = "Idle" /\ state' = "Preparing" /\ event' = "Prepare"
  \/ /\ state = "Preparing" /\ state' = "Admitting" /\ event' = "Prepared"
  \/ /\ state = "Admitting" /\ state' = "Committing" /\ event' = "Commit"
  \/ /\ state = "Committing" /\ state' = "Idle" /\ event' = "Committed"
  \/ /\ state = "Idle" /\ state' = "Closed" /\ event' = "Stop"
  \/ /\ state = "Preparing" /\ state' = "Closed" /\ event' = "Stop"
  \/ /\ state = "Admitting" /\ state' = "Closed" /\ event' = "Stop"
  \/ /\ state = "Committing" /\ state' = "Closed" /\ event' = "Stop"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
