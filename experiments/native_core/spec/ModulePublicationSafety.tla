---- MODULE ModulePublicationSafety ----
EXTENDS ModulePublicationPhase, Naturals
VARIABLES committed, candidate, pending, serial, ticket, attempted,
          previousCommitted, previousPending, previousTicket, last
vars == <<state,event,committed,candidate,pending,serial,ticket,attempted,
          previousCommitted,previousPending,previousTicket,last>>

SafetyInit ==
  /\ Init /\ committed=0 /\ candidate=0 /\ pending=0
  /\ serial=0 /\ ticket=0 /\ attempted=0
  /\ previousCommitted=0 /\ previousPending=0 /\ previousTicket=0 /\ last="init"

StartOperation ==
  /\ Next /\ event'="Start"
  /\ candidate' \in 1..2 /\ (pending=0 \/ candidate'=pending)
  /\ last'="start" /\ UNCHANGED <<committed,pending,serial,ticket,attempted>>

OfferRetry ==
  /\ pending#0 /\ serial<4 /\ Next /\ event'="OfferRetry"
  /\ serial'=serial+1 /\ ticket'=serial' /\ last'="offer"
  /\ UNCHANGED <<committed,candidate,pending,attempted>>

OfferApply ==
  /\ pending=0 /\ serial<3 /\ Next /\ event'="OfferApply"
  /\ serial'=serial+1 /\ ticket'=serial' /\ last'="offer"
  /\ UNCHANGED <<committed,candidate,pending,attempted>>

Finish ==
  /\ Next /\ event'="Finish" /\ last'="finish"
  /\ UNCHANGED <<committed,candidate,pending,serial,ticket,attempted>>

RetryOK ==
  /\ Next /\ event'="RetryOK" /\ attempted' \in 1..4 /\ attempted'=ticket
  /\ pending'=0 /\ ticket'=0 /\ last'="retryok"
  /\ UNCHANGED <<committed,candidate,serial>>

RetryFailed ==
  /\ Next /\ event'="RetryFailed" /\ attempted' \in 1..4 /\ attempted'=ticket
  /\ ticket'=0 /\ last'="retryfailed"
  /\ UNCHANGED <<committed,candidate,pending,serial>>

ApplyOK ==
  /\ Next /\ event'="ApplyOK" /\ attempted' \in 1..4 /\ attempted'=ticket
  /\ committed'=candidate /\ ticket'=0 /\ last'="applyok"
  /\ UNCHANGED <<candidate,pending,serial>>

ApplyFailure ==
  /\ Next /\ event'="ApplyNeedsCleanup" /\ attempted' \in 1..4 /\ attempted'=ticket
  /\ pending'=candidate /\ serial'=serial+1 /\ ticket'=serial' /\ last'="applyfailed"
  /\ UNCHANGED <<committed,candidate>>

Cleanup ==
  /\ Next /\ event'="CleanupSettled" /\ attempted' \in 1..4 /\ attempted'=ticket
  /\ pending' \in {0,candidate} /\ ticket'=0
  /\ last'=IF pending'=0 THEN "cleanupok" ELSE "cleanupfailed"
  /\ UNCHANGED <<committed,candidate,serial>>

Stale ==
  /\ state \in {"RetryAwait","ApplyAwait","CleanupAwait"}
  /\ attempted' \in 1..4 /\ attempted'#ticket /\ last'="stale"
  /\ UNCHANGED <<state,event,committed,candidate,pending,serial,ticket>>

SafetyNext ==
  /\ (StartOperation \/ OfferRetry \/ OfferApply \/ Finish \/ RetryOK \/ RetryFailed
      \/ ApplyOK \/ ApplyFailure \/ Cleanup \/ Stale)
  /\ previousCommitted'=committed /\ previousPending'=pending /\ previousTicket'=ticket

SafetySpec == SafetyInit /\ [][SafetyNext]_vars
PublicationType ==
  /\ TypeOK /\ committed \in 0..2 /\ candidate \in 0..2 /\ pending \in 0..2
  /\ serial \in 0..4 /\ ticket \in 0..4
  /\ (state \in {"RetryAwait","ApplyAwait","CleanupAwait"}) <=> (ticket#0)
CommitExact ==
  /\ last="applyok" => attempted=previousTicket /\ committed=candidate
  /\ last#"applyok" => committed=previousCommitted
PendingExact ==
  /\ last="applyfailed" => pending=candidate
  /\ last="retryfailed" => pending=previousPending /\ pending#0
  /\ last="cleanupfailed" => pending=candidate /\ pending#0
StalePreserves ==
  last="stale" => committed=previousCommitted /\ pending=previousPending /\ ticket=previousTicket
====
