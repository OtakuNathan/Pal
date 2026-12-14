\* GENERATED from control_text_join.inc -- DO NOT EDIT
\* Extend ControlTextJoinPhase in a separate module for business properties.
---- MODULE ControlTextJoinPhase ----

VARIABLES state, event

States == {"Borrowed", "WaitWatcher", "WaitAction", "Joined"}
Events == {"Action", "Watcher"}
AllowedTerminals == {"Joined"}

Init == state = "Borrowed" /\ event = "NONE"

Next ==
  \/ /\ state = "Borrowed" /\ state' = "WaitWatcher" /\ event' = "Action"
  \/ /\ state = "Borrowed" /\ state' = "WaitAction" /\ event' = "Watcher"
  \/ /\ state = "WaitWatcher" /\ state' = "Joined" /\ event' = "Watcher"
  \/ /\ state = "WaitAction" /\ state' = "Joined" /\ event' = "Action"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
