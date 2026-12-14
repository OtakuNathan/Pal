\* GENERATED from dreaming_attempt.inc -- DO NOT EDIT
\* Extend DreamingAttempt in a separate module for business properties.
---- MODULE DreamingAttempt ----

VARIABLES state, event

States == {"Scheduled", "Publishing", "Completed", "Failed"}
Events == {"Reviewed", "NoChanges", "Rejected", "Published"}
AllowedTerminals == {"Completed", "Failed"}

Init == state = "Scheduled" /\ event = "NONE"

Next ==
  \/ /\ state = "Scheduled" /\ state' = "Publishing" /\ event' = "Reviewed"
  \/ /\ state = "Scheduled" /\ state' = "Completed" /\ event' = "NoChanges"
  \/ /\ state = "Scheduled" /\ state' = "Failed" /\ event' = "Rejected"
  \/ /\ state = "Publishing" /\ state' = "Failed" /\ event' = "Rejected"
  \/ /\ state = "Publishing" /\ state' = "Completed" /\ event' = "Published"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
