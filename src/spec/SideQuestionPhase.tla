\* GENERATED from side_question_phase.inc -- DO NOT EDIT
\* Extend SideQuestionPhase in a separate module for business properties.
---- MODULE SideQuestionPhase ----

VARIABLES state, event

States == {"Idle", "Preparing", "Opening", "Observing", "Joining", "Tools", "Faulted"}
Events == {"Begin", "Measure", "Open", "Observe", "Join", "ReadBatch", "Resume", "Finish", "Fault"}
AllowedTerminals == {"Faulted"}

Init == state = "Idle" /\ event = "NONE"

Next ==
  \/ /\ state = "Idle" /\ state' = "Preparing" /\ event' = "Begin"
  \/ /\ state = "Preparing" /\ state' = "Preparing" /\ event' = "Measure"
  \/ /\ state = "Preparing" /\ state' = "Opening" /\ event' = "Open"
  \/ /\ state = "Opening" /\ state' = "Observing" /\ event' = "Observe"
  \/ /\ state = "Observing" /\ state' = "Observing" /\ event' = "Observe"
  \/ /\ state = "Opening" /\ state' = "Joining" /\ event' = "Join"
  \/ /\ state = "Observing" /\ state' = "Joining" /\ event' = "Join"
  \/ /\ state = "Preparing" /\ state' = "Idle" /\ event' = "Finish"
  \/ /\ state = "Opening" /\ state' = "Idle" /\ event' = "Finish"
  \/ /\ state = "Joining" /\ state' = "Tools" /\ event' = "ReadBatch"
  \/ /\ state = "Tools" /\ state' = "Preparing" /\ event' = "Resume"
  \/ /\ state = "Tools" /\ state' = "Idle" /\ event' = "Finish"
  \/ /\ state = "Joining" /\ state' = "Idle" /\ event' = "Finish"
  \/ /\ state = "Preparing" /\ state' = "Faulted" /\ event' = "Fault"
  \/ /\ state = "Opening" /\ state' = "Faulted" /\ event' = "Fault"
  \/ /\ state = "Observing" /\ state' = "Faulted" /\ event' = "Fault"
  \/ /\ state = "Joining" /\ state' = "Faulted" /\ event' = "Fault"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
