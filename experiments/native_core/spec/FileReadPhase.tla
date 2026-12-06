\* GENERATED from file_read_phase.inc -- DO NOT EDIT
\* Extend FileReadPhase in a separate module for business properties.
---- MODULE FileReadPhase ----

VARIABLES state, event

States == {"Reading", "Observed", "Authorized", "Rendering", "Rendered", "Published", "Refused"}
Events == {"Observe", "Authorize", "Render", "Complete", "Publish", "Fail"}
AllowedTerminals == {"Published", "Refused"}

Init == state = "Reading" /\ event = "NONE"

Next ==
  \/ /\ state = "Reading" /\ state' = "Observed" /\ event' = "Observe"
  \/ /\ state = "Observed" /\ state' = "Authorized" /\ event' = "Authorize"
  \/ /\ state = "Authorized" /\ state' = "Rendering" /\ event' = "Render"
  \/ /\ state = "Rendering" /\ state' = "Rendered" /\ event' = "Complete"
  \/ /\ state = "Rendered" /\ state' = "Published" /\ event' = "Publish"
  \/ /\ state = "Reading" /\ state' = "Refused" /\ event' = "Fail"
  \/ /\ state = "Observed" /\ state' = "Refused" /\ event' = "Fail"
  \/ /\ state = "Authorized" /\ state' = "Refused" /\ event' = "Fail"
  \/ /\ state = "Rendering" /\ state' = "Refused" /\ event' = "Fail"
  \/ /\ state = "Rendered" /\ state' = "Refused" /\ event' = "Fail"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
