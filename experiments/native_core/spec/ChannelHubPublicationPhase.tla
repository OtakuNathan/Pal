\* GENERATED from hub_publication_phase.inc -- DO NOT EDIT
\* Extend ChannelHubPublicationPhase in a separate module for business properties.
---- MODULE ChannelHubPublicationPhase ----

VARIABLES state, event

States == {"Idle", "Pending"}
Events == {"Prepare", "Commit", "Abort"}
AllowedTerminals == {}

Init == state = "Idle" /\ event = "NONE"

Next ==
  \/ /\ state = "Idle" /\ state' = "Pending" /\ event' = "Prepare"
  \/ /\ state = "Pending" /\ state' = "Idle" /\ event' = "Commit"
  \/ /\ state = "Pending" /\ state' = "Idle" /\ event' = "Abort"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
