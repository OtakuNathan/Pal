---- MODULE SnapshotOwnershipSafety ----
EXTENDS SnapshotRefPhase, Naturals
VARIABLES ledgerState, ledgerEvent, owners, pending, ticket, nextTicket,
          priorLedger, priorTicket, attempted, last
Ledger == INSTANCE SnapshotLedgerPhase WITH state <- ledgerState, event <- ledgerEvent
Owners == {"history", "request", "loan", "durable"}
Tickets == 1..3

(* One immutable file identity; owners and pending delivery are finite
   abstractions. A ticket grants exactly one physical retirement attempt.
   Failed unlink returns the identity to Live. Successful unlink cannot
   be resurrected by ordinary retention. Restore is an external fenced
   recovery operation and not an ordinary retention transition. *)
SafetyInit ==
  /\ Init /\ Ledger!Init
  /\ owners={} /\ pending=TRUE
  /\ ticket=0 /\ nextTicket=1
  /\ priorLedger=ledgerState /\ priorTicket=0 /\ attempted=0 /\ last="init"

Acquire ==
  /\ state="Live" /\ ledgerState# "Closed"
  /\ \E owner \in Owners: owners'=owners \cup {owner}
  /\ last'="acquire"
  /\ UNCHANGED <<state,event,ledgerState,ledgerEvent,pending,ticket,nextTicket,attempted>>

Release ==
  /\ ledgerState#"Closed"
  /\ \E owner \in Owners: owners'=owners \ {owner}
  /\ last'="release"
  /\ UNCHANGED <<state,event,ledgerState,ledgerEvent,pending,ticket,nextTicket,attempted>>

Delivery ==
  /\ ledgerState#"Closed"
  /\ pending'=FALSE
  /\ last'="deliver"
  /\ UNCHANGED <<state,event,ledgerState,ledgerEvent,owners,ticket,nextTicket,attempted>>

Transfer ==
  /\ state="Live" /\ ledgerState#"Closed" /\ owners#{}
  /\ \E predecessor \in owners, successor \in Owners:
       owners'=(owners \ {predecessor}) \cup {successor}
  /\ last'="transfer"
  /\ UNCHANGED <<state,event,ledgerState,ledgerEvent,pending,ticket,nextTicket,attempted>>

Claim ==
  /\ ledgerState="Active" /\ owners={} /\ ~pending
  /\ nextTicket \in Tickets
  /\ Next /\ event'="Claim"
  /\ ticket'=nextTicket /\ nextTicket'=nextTicket+1
  /\ last'="claim" /\ attempted'=0
  /\ UNCHANGED <<ledgerState,ledgerEvent,owners,pending>>

Settle ==
  /\ state="Retiring" /\ ledgerState#"Closed"
  /\ \E submitted \in Tickets:
       /\ attempted'=submitted
       /\ IF submitted=ticket THEN
            /\ Next /\ event' \in {"Retry","Finish"}
            /\ ticket'=0 /\ last'="settle"
          ELSE
            /\ UNCHANGED <<state,event,ticket>>
            /\ last'="refused"
  /\ UNCHANGED <<ledgerState,ledgerEvent,owners,pending,nextTicket>>

Disable ==
  /\ Ledger!Next /\ ledgerEvent'="Disable"
  /\ last'="disable"
  /\ UNCHANGED <<state,event,owners,pending,ticket,nextTicket,attempted>>

Close ==
  /\ state#"Retiring"
  /\ Ledger!Next /\ ledgerEvent'="Close"
  /\ owners'={} /\ pending'=FALSE /\ last'="close"
  /\ UNCHANGED <<state,event,ticket,nextTicket,attempted>>

SafetyNext ==
  /\ (Acquire \/ Release \/ Delivery \/ Transfer \/ Claim \/ Settle \/ Disable \/ Close)
  /\ priorLedger'=ledgerState /\ priorTicket'=ticket

SafetySpec == SafetyInit /\ [][SafetyNext]_<<state,event,ledgerState,ledgerEvent,owners,pending,ticket,nextTicket,priorLedger,priorTicket,attempted,last>>
NoOwnerDuringRetirement == state \in {"Retiring","Retired"} => owners={} /\ ~pending
NoClaimAfterDisable == last="claim" => priorLedger="Active"
ExactSettlement == last="settle" => priorTicket#0 /\ attempted=priorTicket
TicketCoherent == (state="Retiring" <=> ticket#0) /\ (ticket#0 => ticket<nextTicket)
NoGapInTransfer == last="transfer" => owners#{}
ClosedJoined == ledgerState="Closed" => state#"Retiring" /\ owners={} /\ ~pending
====
