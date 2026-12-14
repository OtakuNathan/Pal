\* GENERATED from embedding_migration_phase.inc -- DO NOT EDIT
\* Extend EmbeddingMigrationPhase in a separate module for business properties.
---- MODULE EmbeddingMigrationPhase ----

VARIABLES state, event

States == {"Creating", "Preparing", "Reindexing", "Publishing", "Configuring", "Completed"}
Events == {"Candidate", "Pin", "Rebuild", "Progress", "Verify", "Published", "Finish", "Note"}
AllowedTerminals == {"Completed"}

Init == state = "Creating" /\ event = "NONE"

Next ==
  \/ /\ state = "Creating" /\ state' = "Preparing" /\ event' = "Candidate"
  \/ /\ state = "Preparing" /\ state' = "Preparing" /\ event' = "Pin"
  \/ /\ state = "Reindexing" /\ state' = "Preparing" /\ event' = "Pin"
  \/ /\ state = "Publishing" /\ state' = "Preparing" /\ event' = "Pin"
  \/ /\ state = "Preparing" /\ state' = "Reindexing" /\ event' = "Rebuild"
  \/ /\ state = "Reindexing" /\ state' = "Reindexing" /\ event' = "Rebuild"
  \/ /\ state = "Publishing" /\ state' = "Reindexing" /\ event' = "Rebuild"
  \/ /\ state = "Reindexing" /\ state' = "Reindexing" /\ event' = "Progress"
  \/ /\ state = "Publishing" /\ state' = "Publishing" /\ event' = "Progress"
  \/ /\ state = "Reindexing" /\ state' = "Publishing" /\ event' = "Verify"
  \/ /\ state = "Publishing" /\ state' = "Publishing" /\ event' = "Verify"
  \/ /\ state = "Publishing" /\ state' = "Configuring" /\ event' = "Published"
  \/ /\ state = "Configuring" /\ state' = "Configuring" /\ event' = "Published"
  \/ /\ state = "Configuring" /\ state' = "Completed" /\ event' = "Finish"
  \/ /\ state = "Creating" /\ state' = "Creating" /\ event' = "Note"
  \/ /\ state = "Preparing" /\ state' = "Preparing" /\ event' = "Note"
  \/ /\ state = "Reindexing" /\ state' = "Reindexing" /\ event' = "Note"
  \/ /\ state = "Publishing" /\ state' = "Publishing" /\ event' = "Note"
  \/ /\ state = "Configuring" /\ state' = "Configuring" /\ event' = "Note"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
