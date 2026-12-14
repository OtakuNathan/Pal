\* GENERATED from package_job_phase.inc -- DO NOT EDIT
\* Extend PackageJobPhase in a separate module for business properties.
---- MODULE PackageJobPhase ----

VARIABLES state, event

States == {"Start", "Opening", "Executing", "Handoff", "Joined", "Background", "Saving", "Notifying", "Recording", "Done"}
Events == {"Open", "Launch", "Timeout", "Complete", "Published", "Notify", "Receipt", "Finish", "Fail"}
AllowedTerminals == {"Done"}

Init == state = "Start" /\ event = "NONE"

Next ==
  \/ /\ state = "Start" /\ state' = "Opening" /\ event' = "Open"
  \/ /\ state = "Opening" /\ state' = "Executing" /\ event' = "Launch"
  \/ /\ state = "Opening" /\ state' = "Done" /\ event' = "Fail"
  \/ /\ state = "Executing" /\ state' = "Handoff" /\ event' = "Timeout"
  \/ /\ state = "Executing" /\ state' = "Saving" /\ event' = "Complete"
  \/ /\ state = "Handoff" /\ state' = "Joined" /\ event' = "Complete"
  \/ /\ state = "Handoff" /\ state' = "Background" /\ event' = "Published"
  \/ /\ state = "Handoff" /\ state' = "Background" /\ event' = "Fail"
  \/ /\ state = "Joined" /\ state' = "Saving" /\ event' = "Published"
  \/ /\ state = "Joined" /\ state' = "Saving" /\ event' = "Fail"
  \/ /\ state = "Background" /\ state' = "Saving" /\ event' = "Complete"
  \/ /\ state = "Saving" /\ state' = "Notifying" /\ event' = "Notify"
  \/ /\ state = "Saving" /\ state' = "Done" /\ event' = "Finish"
  \/ /\ state = "Saving" /\ state' = "Done" /\ event' = "Fail"
  \/ /\ state = "Notifying" /\ state' = "Recording" /\ event' = "Receipt"
  \/ /\ state = "Recording" /\ state' = "Done" /\ event' = "Finish"
  \/ /\ state = "Recording" /\ state' = "Done" /\ event' = "Fail"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
