\* GENERATED from sse_line_phase.inc -- DO NOT EDIT
\* Extend SseLinePhase in a separate module for business properties.
---- MODULE SseLinePhase ----

VARIABLES state, event

States == {"Line", "AfterCR", "Failed"}
Events == {"CR", "LF", "Resume", "Fault"}
AllowedTerminals == {"Failed"}

Init == state = "Line" /\ event = "NONE"

Next ==
  \/ /\ state = "Line" /\ state' = "AfterCR" /\ event' = "CR"
  \/ /\ state = "Line" /\ state' = "Line" /\ event' = "LF"
  \/ /\ state = "AfterCR" /\ state' = "Line" /\ event' = "Resume"
  \/ /\ state = "Line" /\ state' = "Failed" /\ event' = "Fault"
  \/ /\ state = "AfterCR" /\ state' = "Failed" /\ event' = "Fault"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
