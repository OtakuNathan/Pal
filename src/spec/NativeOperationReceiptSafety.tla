---- MODULE NativeOperationReceiptSafety ----
EXTENDS ModelObservationSlot, Naturals
CONSTANT MaxTicket
VARIABLES nextTicket, pending, dispatched, active, queued, ready, consumed, joined, shutdownSeen
vars == <<state,event,nextTicket,pending,dispatched,active,queued,ready,consumed,joined,shutdownSeen>>

SafetyInit ==
  /\ Init /\ nextTicket=1 /\ pending=0 /\ dispatched=FALSE /\ active=0
  /\ queued=0 /\ ready=FALSE /\ consumed=0 /\ joined=0 /\ shutdownSeen=FALSE
Admit ==
  /\ state="Idle" /\ consumed=joined /\ nextTicket<=MaxTicket
  /\ Next /\ event'="Admit" /\ pending'=nextTicket /\ nextTicket'=nextTicket+1
  /\ UNCHANGED <<dispatched,active,queued,ready,consumed,joined>>
Dispatch ==
  /\ state="Pending" /\ ~dispatched /\ dispatched'=TRUE
  /\ UNCHANGED <<state,event,nextTicket,pending,active,queued,ready,consumed,joined>>
Refuse ==
  /\ state="Pending" /\ ~dispatched /\ Next /\ event'="Refuse"
  /\ pending'=0 /\ UNCHANGED <<nextTicket,dispatched,active,queued,ready,consumed,joined>>
Start ==
  /\ state="Pending" /\ dispatched /\ active=0 /\ pending>joined
  /\ active'=pending
  /\ UNCHANGED <<state,event,nextTicket,pending,dispatched,queued,ready,consumed,joined>>
Publish ==
  /\ active=pending /\ active#0 /\ queued=0 /\ ~ready
  /\ queued'=active
  /\ UNCHANGED <<state,event,nextTicket,pending,dispatched,active,ready,consumed,joined>>
Wake ==
  /\ queued#0 /\ ~ready /\ ready'=TRUE
  /\ UNCHANGED <<state,event,nextTicket,pending,dispatched,active,queued,consumed,joined>>
Take ==
  /\ state="Pending" /\ ready /\ queued=pending
  /\ Next /\ event'="Join" /\ consumed'=pending
  /\ pending'=0 /\ queued'=0 /\ ready'=FALSE /\ dispatched'=FALSE
  /\ UNCHANGED <<nextTicket,active,joined>>
Finish ==
  /\ active#0 /\ (consumed=active \/ (ready /\ queued=active))
  /\ joined'=active /\ active'=0
  /\ UNCHANGED <<state,event,nextTicket,pending,dispatched,queued,ready,consumed>>
Close ==
  /\ state="Idle" /\ consumed=joined /\ Next /\ event'="Close"
  /\ UNCHANGED <<nextTicket,pending,dispatched,active,queued,ready,consumed,joined>>
Abandon ==
  /\ state="Pending" /\ active=0 /\ ready /\ queued=pending /\ joined=pending
  /\ Next /\ event'="Abandon"
  /\ pending'=0 /\ queued'=0 /\ ready'=FALSE /\ dispatched'=FALSE
  /\ UNCHANGED <<nextTicket,active,consumed,joined>>
ObserveShutdown ==
  /\ state="Idle" /\ consumed=joined /\ shutdownSeen'=TRUE
  /\ UNCHANGED <<state,event,nextTicket,pending,dispatched,active,queued,ready,consumed,joined>>
SafetyNext ==
  \/ ((Admit \/ Dispatch \/ Refuse \/ Start \/ Publish \/ Wake \/ Take \/ Finish \/ Close \/ Abandon)
      /\ shutdownSeen'=FALSE)
  \/ ObserveShutdown
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
CreditOwned == (state="Pending")=(pending#0)
QueuedExact == queued=0 \/ queued=pending
WakeAfterValue == ready => queued#0
NoOverlappingOperation == active#0 => pending=active \/ pending=0
ShutdownJoined == shutdownSeen => state="Idle" /\ pending=0 /\ active=0 /\ consumed=joined
ClosedClear == state="Closed" => pending=0 /\ queued=0 /\ ~ready /\ active=0
====
