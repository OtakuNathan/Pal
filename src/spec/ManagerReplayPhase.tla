\* GENERATED from manager_replay_phase.inc -- DO NOT EDIT
\* Extend ManagerReplayPhase in a separate module for business properties.
---- MODULE ManagerReplayPhase ----

VARIABLES state, event

States == {"Free", "Live", "Joined", "Retired"}
Events == {"Reserve", "Join", "Retire"}
AllowedTerminals == {"Retired"}

Init == state = "Free" /\ event = "NONE"

Next ==
  \/ /\ state = "Free" /\ state' = "Live" /\ event' = "Reserve"
  \/ /\ state = "Live" /\ state' = "Joined" /\ event' = "Join"
  \/ /\ state = "Joined" /\ state' = "Retired" /\ event' = "Retire"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
