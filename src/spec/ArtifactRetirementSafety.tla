---- MODULE ArtifactRetirementSafety ----
EXTENDS ArtifactRetirementPhase, Naturals

\* One bounded durable pending attempt. A failed or interrupted attempt
\* leaves its debt for the next independently published attempt.
VARIABLES published, debt, observed, removed, settledReceipt
vars == <<state,event,published,debt,observed,removed,settledReceipt>>
SafetyInit ==
  /\ Init /\ published=FALSE /\ debt=FALSE /\ observed="none"
  /\ removed=FALSE /\ settledReceipt=0
Publish ==
  /\ state="Start" /\ Next /\ event'="Publish"
  /\ published'=TRUE /\ debt'=TRUE
  /\ UNCHANGED <<observed,removed,settledReceipt>>
Observe ==
  /\ state="Pending" /\ published /\ debt /\ observed="none"
  /\ observed' \in {"success","failure"}
  /\ UNCHANGED <<state,event,published,debt,removed,settledReceipt>>
Settle ==
  /\ state="Pending" /\ published /\ debt
  /\ settledReceipt' \in {1,2} /\ settledReceipt'=1
  /\ ( ( /\ observed="success" /\ Next /\ event'="Complete"
         /\ removed'=TRUE /\ debt'=FALSE )
       \/ ( /\ observed="failure" /\ Next /\ event'="Retain"
            /\ UNCHANGED <<removed,debt>> ) )
  /\ UNCHANGED <<published,observed>>
\* Invalid receipt or database failure does not publish a state change.
Refuse == /\ state="Pending" /\ UNCHANGED vars
SafetyNext == Publish \/ Observe \/ Settle \/ Refuse
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
PendingBeforeEffect == observed#"none" => published
ExactSettlement == state \in {"Done","Failed"} => settledReceipt=1
CompleteNeedsCleanup == state="Done" => observed="success"
AtomicMetadataRetirement == removed <=> (state="Done" /\ ~debt)
FailureRetainsDebt == state="Failed" => (debt /\ ~removed /\ observed="failure")
====
