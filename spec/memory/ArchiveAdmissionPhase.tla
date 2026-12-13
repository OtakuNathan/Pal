\* GENERATED from archive_admission.inc -- DO NOT EDIT
\* Extend ArchiveAdmissionPhase in a separate module for business properties.
---- MODULE ArchiveAdmissionPhase ----

VARIABLES state, event

States == {"Prepared", "Committed"}
Events == {"Authorize"}
AllowedTerminals == {"Committed"}

Init == state = "Prepared" /\ event = "NONE"

Next ==
  \/ /\ state = "Prepared" /\ state' = "Committed" /\ event' = "Authorize"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
