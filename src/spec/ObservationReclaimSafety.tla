---- MODULE ObservationReclaimSafety ----
EXTENDS ModelObservationSlot, Naturals
CONSTANT MaxTicket
VARIABLES nextTicket, pending, dispatched, active, queued, ready, consumed, joined, reclaimed
vars == <<state,event,nextTicket,pending,dispatched,active,queued,ready,consumed,joined,reclaimed>>
SafetyInit ==
  /\ Init /\ nextTicket=1 /\ pending=0 /\ dispatched=FALSE /\ active=0
  /\ queued=0 /\ ready=FALSE /\ consumed=0 /\ joined=0 /\ reclaimed=FALSE
Admit ==
  /\ state="Idle" /\ nextTicket<=MaxTicket
  /\ Next /\ event'="Admit" /\ pending'=nextTicket /\ nextTicket'=nextTicket+1
  /\ UNCHANGED <<dispatched,active,queued,ready,consumed,joined,reclaimed>>
Dispatch ==
  /\ state="Pending" /\ ~dispatched /\ dispatched'=TRUE
  /\ UNCHANGED <<state,event,nextTicket,pending,active,queued,ready,consumed,joined,reclaimed>>
Refuse ==
  /\ state="Pending" /\ ~dispatched /\ Next /\ event'="Refuse"
  /\ pending'=0 /\ UNCHANGED <<nextTicket,dispatched,active,queued,ready,consumed,joined,reclaimed>>
Start ==
  /\ state="Pending" /\ dispatched /\ active=0 /\ pending>joined
  /\ active'=pending
  /\ UNCHANGED <<state,event,nextTicket,pending,dispatched,queued,ready,consumed,joined,reclaimed>>
Publish ==
  /\ active=pending /\ active#0 /\ queued=0 /\ ~ready
  /\ queued'=active
  /\ UNCHANGED <<state,event,nextTicket,pending,dispatched,active,ready,consumed,joined,reclaimed>>
Wake ==
  /\ queued#0 /\ ~ready /\ ready'=TRUE
  /\ UNCHANGED <<state,event,nextTicket,pending,dispatched,active,queued,consumed,joined,reclaimed>>
Take ==
  /\ state="Pending" /\ ready /\ queued=pending
  /\ Next /\ event'="Join" /\ consumed'=pending
  /\ pending'=0 /\ queued'=0 /\ ready'=FALSE /\ dispatched'=FALSE
  /\ UNCHANGED <<nextTicket,active,joined,reclaimed>>
Finish ==
  /\ active#0 /\ (consumed=active \/ (ready /\ queued=active))
  /\ joined'=active /\ active'=0
  /\ UNCHANGED <<state,event,nextTicket,pending,dispatched,queued,ready,consumed,reclaimed>>
Close ==
  /\ state="Idle" /\ Next /\ event'="Close"
  /\ UNCHANGED <<nextTicket,pending,dispatched,active,queued,ready,consumed,joined,reclaimed>>
Reclaim ==
  /\ state="Closed" /\ ~reclaimed /\ consumed=joined /\ reclaimed'=TRUE
  /\ UNCHANGED <<state,event,nextTicket,pending,dispatched,active,queued,ready,consumed,joined>>
SafetyNext == Admit \/ Dispatch \/ Refuse \/ Start \/ Publish \/ Wake \/ Take \/ Finish \/ Close \/ Reclaim
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
CreditOwned == (state="Pending")=(pending#0)
ReclaimedAfterAccess == reclaimed => state="Closed" /\ active=0 /\ pending=0
NoAccessAfterReclaim == active#0 => ~reclaimed
NoUnjoinedReuse == active#0 => active>joined
====
