\* GENERATED from compact_admission_phase.inc -- DO NOT EDIT
\* Extend CompactAdmissionPhase in a separate module for business properties.
---- MODULE CompactAdmissionPhase ----

VARIABLES state, event

States == {"Source", "Pending", "PendingCount", "Describe", "Submit", "Successor", "Binding", "Complete", "Refused"}
Events == {"PreparePending", "CountPending", "AllowDescribe", "Authorize", "Submitted", "CheckSuccessor", "Accept", "Reject"}
AllowedTerminals == {"Complete", "Refused"}

Init == state = "Source" /\ event = "NONE"

Next ==
  \/ /\ state = "Source" /\ state' = "Pending" /\ event' = "PreparePending"
  \/ /\ state = "Source" /\ state' = "Describe" /\ event' = "AllowDescribe"
  \/ /\ state = "Pending" /\ state' = "PendingCount" /\ event' = "CountPending"
  \/ /\ state = "Pending" /\ state' = "Describe" /\ event' = "AllowDescribe"
  \/ /\ state = "PendingCount" /\ state' = "Describe" /\ event' = "AllowDescribe"
  \/ /\ state = "Describe" /\ state' = "Submit" /\ event' = "Authorize"
  \/ /\ state = "Submit" /\ state' = "Successor" /\ event' = "Submitted"
  \/ /\ state = "Successor" /\ state' = "Binding" /\ event' = "CheckSuccessor"
  \/ /\ state = "Binding" /\ state' = "Complete" /\ event' = "Accept"
  \/ /\ state = "Source" /\ state' = "Refused" /\ event' = "Reject"
  \/ /\ state = "Pending" /\ state' = "Refused" /\ event' = "Reject"
  \/ /\ state = "PendingCount" /\ state' = "Refused" /\ event' = "Reject"
  \/ /\ state = "Describe" /\ state' = "Refused" /\ event' = "Reject"
  \/ /\ state = "Submit" /\ state' = "Refused" /\ event' = "Reject"
  \/ /\ state = "Successor" /\ state' = "Refused" /\ event' = "Reject"
  \/ /\ state = "Binding" /\ state' = "Refused" /\ event' = "Reject"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
