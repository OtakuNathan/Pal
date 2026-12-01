\* GENERATED from snapshot_ledger_phase.inc -- DO NOT EDIT
\* Extend SnapshotLedgerPhase in a separate module for business properties.
---- MODULE SnapshotLedgerPhase ----

VARIABLES state, event

States == {"Active", "Conservative", "Closed"}
Events == {"Disable", "Close"}
AllowedTerminals == {"Closed"}

Init == state = "Active" /\ event = "NONE"

Next ==
  \/ /\ state = "Active" /\ state' = "Conservative" /\ event' = "Disable"
  \/ /\ state = "Active" /\ state' = "Closed" /\ event' = "Close"
  \/ /\ state = "Conservative" /\ state' = "Closed" /\ event' = "Close"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
