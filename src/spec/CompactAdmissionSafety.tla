---- MODULE CompactAdmissionSafety ----
EXTENDS CompactAdmissionPhase, Naturals

VARIABLES previous, premium, resident, uncertain, charged, witnessed, descriptions, submissions
vars == <<state, event, previous, premium, resident, uncertain, charged, witnessed, descriptions, submissions>>

SafetyInit ==
  /\ Init /\ previous = state /\ premium \in BOOLEAN /\ resident \in BOOLEAN
  /\ uncertain = FALSE /\ charged = FALSE /\ witnessed = FALSE
  /\ descriptions = 0 /\ submissions = 0

SafetyNext ==
  /\ Next /\ previous' = state /\ UNCHANGED <<premium, resident>>
  \* premium means above a configured price ceiling. An explicit opt-in
  \* removes that ceiling before admission. Portable callers retain their
  \* distinct accounting path for historical contract tests.
  /\ ((resident /\ premium /\ state = "Source") => event' = "Reject")
  /\ uncertain' \in BOOLEAN
  /\ descriptions' = IF event' = "Authorize" THEN descriptions + 1 ELSE descriptions
  /\ submissions' = IF event' = "Submitted" THEN submissions + 1 ELSE submissions
  /\ witnessed' = (witnessed \/ event' = "Submitted" \/ (state = "Submit" /\ event' = "Reject" /\ uncertain'))
  /\ charged' = (charged \/ (premium /\ state = "Submit" /\
                          (event' = "Submitted" \/ (event' = "Reject" /\ uncertain'))))

SafetySpec == SafetyInit /\ [][SafetyNext]_vars
OneAttempt == descriptions <= 1 /\ submissions <= descriptions
SubmissionOrdered == state = "Successor" => previous = "Submit" /\ event = "Submitted"
BudgetChecked == state = "Binding" => previous = "Successor" /\ event = "CheckSuccessor"
SuccessorChecked == state = "Complete" => previous = "Binding" /\ event = "Accept"
CountRequested == state = "PendingCount" => previous = "Pending" /\ event = "CountPending"
ResidentPriceBound == (resident /\ premium) =>
  (state \in {"Source", "Refused"} /\ descriptions = 0 /\ submissions = 0 /\ ~charged)
ChargeExact == charged = (premium /\ witnessed)
====
