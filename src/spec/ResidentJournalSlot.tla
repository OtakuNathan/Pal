\* GENERATED from journal_slot.inc -- DO NOT EDIT
\* Extend ResidentJournalSlot in a separate module for business properties.
---- MODULE ResidentJournalSlot ----

VARIABLES state, event

States == {"Idle", "Running", "Closed"}
Events == {"Admit", "Join", "Close", "Abandon"}
AllowedTerminals == {"Closed"}

Init == state = "Idle" /\ event = "NONE"

Next ==
  \/ /\ state = "Idle" /\ state' = "Running" /\ event' = "Admit"
  \/ /\ state = "Running" /\ state' = "Idle" /\ event' = "Join"
  \/ /\ state = "Idle" /\ state' = "Closed" /\ event' = "Close"
  \/ /\ state = "Running" /\ state' = "Closed" /\ event' = "Abandon"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
