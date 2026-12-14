\* GENERATED from history_cut_txn.inc -- DO NOT EDIT
\* Extend HistoryCutTxn in a separate module for business properties.
---- MODULE HistoryCutTxn ----

VARIABLES state, event

States == {"Idle", "Prepared"}
Events == {"Prepare", "Publish", "Abort"}
AllowedTerminals == {}

Init == state = "Idle" /\ event = "NONE"

Next ==
  \/ /\ state = "Idle" /\ state' = "Prepared" /\ event' = "Prepare"
  \/ /\ state = "Prepared" /\ state' = "Idle" /\ event' = "Publish"
  \/ /\ state = "Prepared" /\ state' = "Idle" /\ event' = "Abort"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
