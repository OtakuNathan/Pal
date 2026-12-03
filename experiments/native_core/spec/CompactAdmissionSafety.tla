---- MODULE CompactAdmissionSafety ----
EXTENDS CompactAdmissionPhase, Naturals

VARIABLES previous, premium, uncertain, charged, witnessed, descriptions, submissions
vars == <<state, event, previous, premium, uncertain, charged, witnessed, descriptions, submissions>>

SafetyInit ==
  /\ Init /\ previous = state /\ premium \in BOOLEAN
  /\ uncertain = FALSE /\ charged = FALSE /\ witnessed = FALSE
  /\ descriptions = 0 /\ submissions = 0

SafetyNext ==
  /\ Next /\ previous' = state /\ UNCHANGED premium
  /\ uncertain' \in BOOLEAN
  /\ descriptions' = IF event' = "Authorize" THEN descriptions + 1 ELSE descriptions
  /\ submissions' = IF event' = "Submitted" THEN submissions + 1 ELSE submissions
  /\ witnessed' = (witnessed \/ event' = "Submitted" \/ (state = "Submit" /\ event' = "Reject" /\ uncertain'))
  /\ charged' = (charged \/ (premium /\ state = "Submit" /\
                          (event' = "Submitted" \/ (event' = "Reject" /\ uncertain'))))

SafetySpec == SafetyInit /\ [][SafetyNext]_vars
OneAttempt == descriptions <= 1 /\ submissions <= descriptions
SubmissionOrdered == state = "Successor" => previous = "Submit" /\ event = "Submitted"
SuccessorChecked == state = "Complete" => previous = "Successor" /\ event = "Accept"
CountRequested == state = "PendingCount" => previous = "Pending" /\ event = "CountPending"
ChargeExact == charged = (premium /\ witnessed)
====
