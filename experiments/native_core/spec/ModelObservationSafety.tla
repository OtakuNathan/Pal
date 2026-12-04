---- MODULE ModelObservationSafety ----
EXTENDS ModelObservationSlot, Naturals
CONSTANT MaxTicket
VARIABLES nextTicket, pending, queued, ready, delivered, dispatched, producerJoined, last, priorPending, priorReady
vars == <<state,event,nextTicket,pending,queued,ready,delivered,dispatched,producerJoined,last,priorPending,priorReady>>
SafetyInit ==
  /\ Init /\ nextTicket=1 /\ pending=0 /\ queued=0 /\ ready=FALSE
  /\ delivered=0 /\ dispatched=FALSE /\ producerJoined=FALSE /\ last="init" /\ priorPending=0 /\ priorReady=FALSE
Admit ==
  /\ state="Idle" /\ ~producerJoined /\ nextTicket<=MaxTicket
  /\ Next /\ event'="Admit" /\ pending'=nextTicket /\ nextTicket'=nextTicket+1
  /\ dispatched'=FALSE /\ last'="admit" /\ UNCHANGED <<queued,ready,delivered>>
Dispatch ==
  /\ state="Pending" /\ ~dispatched /\ dispatched'=TRUE /\ last'="dispatch"
  /\ UNCHANGED <<state,event,nextTicket,pending,queued,ready,delivered>>
Refuse ==
  /\ state="Pending" /\ ~dispatched /\ Next /\ event'="Refuse"
  /\ pending'=0 /\ last'="refuse"
  /\ UNCHANGED <<nextTicket,queued,ready,delivered,dispatched>>
Complete ==
  /\ state="Pending" /\ dispatched /\ queued=0 /\ queued'=pending
  /\ last'="complete" /\ UNCHANGED <<state,event,nextTicket,pending,ready,delivered,dispatched>>
DiscardActivity ==
  /\ state="Pending" /\ dispatched /\ queued=0 /\ ~ready
  /\ last'="activity"
  /\ UNCHANGED <<state,event,nextTicket,pending,queued,ready,delivered,dispatched>>
Wake ==
  /\ queued#0 /\ ~ready /\ ready'=TRUE /\ last'="wake"
  /\ UNCHANGED <<state,event,nextTicket,pending,queued,delivered,dispatched>>
Take ==
  /\ state="Pending" /\ ~producerJoined
  /\ \E ticket \in 1..MaxTicket:
       /\ ticket=pending /\ queued=ticket /\ ready
       /\ Next /\ event'="Join"
       /\ delivered'=ticket
  /\ pending'=0 /\ queued'=0 /\ ready'=FALSE /\ dispatched'=FALSE /\ last'="take"
  /\ UNCHANGED nextTicket
Close ==
  /\ state="Idle" /\ Next /\ event'="Close"
  /\ last'="close" /\ UNCHANGED <<nextTicket,pending,queued,ready,delivered,dispatched>>
ProducerJoin ==
  /\ state="Pending" /\ dispatched /\ queued=pending /\ ready /\ ~producerJoined
  /\ producerJoined'=TRUE /\ last'="producer_joined"
  /\ UNCHANGED <<state,event,nextTicket,pending,queued,ready,delivered,dispatched>>
Abandon ==
  /\ state="Pending" /\ producerJoined /\ Next /\ event'="Abandon"
  /\ pending'=0 /\ queued'=0 /\ ready'=FALSE /\ dispatched'=FALSE /\ last'="abandon"
  /\ UNCHANGED <<nextTicket,delivered,producerJoined>>
SafetyNext ==
  /\ ((/\ (Admit \/ Dispatch \/ Refuse \/ Complete \/ DiscardActivity \/ Wake \/ Take \/ Close)
        /\ UNCHANGED producerJoined) \/ ProducerJoin \/ Abandon)
  /\ priorPending'=pending /\ priorReady'=ready
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
CreditOwned == (state="Pending")=(pending#0)
QueuedExact == queued=0 \/ queued=pending
WakeAfterValue == ready => queued#0
TakeExact == last="take" => delivered=priorPending /\ delivered#0
TerminalClear == state="Closed" => pending=0 /\ queued=0 /\ ~ready /\ ~dispatched
DispatchOwned == dispatched => state="Pending"
QueuedDispatched == queued#0 => dispatched
TakeAfterWake == last="take" => priorReady
AbandonAfterJoin == last="abandon" => producerJoined
ActivityKeepsCredit == last="activity" => state="Pending" /\ pending=priorPending /\ queued=0 /\ ~ready
====
