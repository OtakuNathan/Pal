\* GENERATED from file_mutation_phase.inc -- DO NOT EDIT
\* Extend FileMutationPhase in a separate module for business properties.
---- MODULE FileMutationPhase ----

VARIABLES state, event

States == {"Observing", "Observed", "Authorized", "Planned", "Admitted", "Joined", "Published", "Refused"}
Events == {"Observe", "Authorize", "Plan", "Admit", "Join", "Publish", "Fail"}
AllowedTerminals == {"Published", "Refused"}

Init == state = "Observing" /\ event = "NONE"

Next ==
  \/ /\ state = "Observing" /\ state' = "Observed" /\ event' = "Observe"
  \/ /\ state = "Observed" /\ state' = "Authorized" /\ event' = "Authorize"
  \/ /\ state = "Authorized" /\ state' = "Planned" /\ event' = "Plan"
  \/ /\ state = "Planned" /\ state' = "Admitted" /\ event' = "Admit"
  \/ /\ state = "Admitted" /\ state' = "Joined" /\ event' = "Join"
  \/ /\ state = "Joined" /\ state' = "Published" /\ event' = "Publish"
  \/ /\ state = "Observing" /\ state' = "Refused" /\ event' = "Fail"
  \/ /\ state = "Observed" /\ state' = "Refused" /\ event' = "Fail"
  \/ /\ state = "Authorized" /\ state' = "Refused" /\ event' = "Fail"
  \/ /\ state = "Planned" /\ state' = "Refused" /\ event' = "Fail"
  \/ /\ state = "Admitted" /\ state' = "Refused" /\ event' = "Fail"
  \/ /\ state = "Joined" /\ state' = "Refused" /\ event' = "Fail"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
