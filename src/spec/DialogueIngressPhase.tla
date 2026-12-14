\* GENERATED from dialogue_ingress_phase.inc -- DO NOT EDIT
\* Extend DialogueIngressPhase in a separate module for business properties.
---- MODULE DialogueIngressPhase ----

VARIABLES state, event

States == {"Fresh", "Reading", "Paused", "Ended", "Failed", "Closing", "Closed"}
Events == {"Start", "Pause", "Resume", "Eof", "Fail", "Close", "Joined"}
AllowedTerminals == {"Closed"}

Init == state = "Fresh" /\ event = "NONE"

Next ==
  \/ /\ state = "Fresh" /\ state' = "Reading" /\ event' = "Start"
  \/ /\ state = "Fresh" /\ state' = "Failed" /\ event' = "Fail"
  \/ /\ state = "Reading" /\ state' = "Paused" /\ event' = "Pause"
  \/ /\ state = "Paused" /\ state' = "Reading" /\ event' = "Resume"
  \/ /\ state = "Reading" /\ state' = "Ended" /\ event' = "Eof"
  \/ /\ state = "Reading" /\ state' = "Failed" /\ event' = "Fail"
  \/ /\ state = "Paused" /\ state' = "Failed" /\ event' = "Fail"
  \/ /\ state = "Ended" /\ state' = "Failed" /\ event' = "Fail"
  \/ /\ state = "Fresh" /\ state' = "Closing" /\ event' = "Close"
  \/ /\ state = "Reading" /\ state' = "Closing" /\ event' = "Close"
  \/ /\ state = "Paused" /\ state' = "Closing" /\ event' = "Close"
  \/ /\ state = "Ended" /\ state' = "Closing" /\ event' = "Close"
  \/ /\ state = "Failed" /\ state' = "Closing" /\ event' = "Close"
  \/ /\ state = "Closing" /\ state' = "Closed" /\ event' = "Joined"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
