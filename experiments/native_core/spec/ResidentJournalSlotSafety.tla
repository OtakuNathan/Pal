---- MODULE ResidentJournalSlotSafety ----
EXTENDS ResidentJournalSlot, Naturals
VARIABLES next, pending, receipt, wake, notifyDue, last, priorPending, joined
Limit == 3
vars == <<state,event,next,pending,receipt,wake,notifyDue,last,priorPending,joined>>
SafetyInit ==
  /\ Init /\ next=1 /\ pending=0 /\ receipt=0
  /\ wake=FALSE /\ notifyDue=FALSE /\ last="init" /\ priorPending=0 /\ joined=0

Admit ==
  /\ state="Idle" /\ next<=Limit /\ Next /\ event'="Admit"
  /\ pending'=next /\ next'=next+1 /\ last'="admit"
  /\ UNCHANGED <<receipt,wake,notifyDue,joined>>
Complete ==
  /\ state="Running" /\ receipt=0
  /\ receipt'=pending /\ notifyDue'=TRUE /\ last'="complete"
  /\ UNCHANGED <<state,event,next,pending,wake,joined>>
Notify ==
  /\ notifyDue /\ wake'=TRUE /\ notifyDue'=FALSE /\ last'="notify"
  /\ UNCHANGED <<state,event,next,pending,receipt,joined>>
Take ==
  /\ state="Running" /\ receipt=pending /\ wake
  /\ \E claimed \in 1..Limit:
       /\ claimed=pending
       /\ Next /\ event'="Join" /\ joined'=claimed
  /\ pending'=0 /\ receipt'=0 /\ wake'=FALSE /\ last'="take"
  /\ UNCHANGED <<next,notifyDue>>
Cancel ==
  /\ state="Running" /\ last'="cancel"
  /\ UNCHANGED <<state,event,next,pending,receipt,wake,notifyDue,joined>>
Close ==
  /\ state="Idle" /\ Next /\ event'="Close" /\ last'="close"
  /\ UNCHANGED <<next,pending,receipt,wake,notifyDue,joined>>
Abandon ==
  /\ state="Running" /\ receipt=pending /\ ~notifyDue
  /\ Next /\ event'="Abandon" /\ last'="abandon"
  /\ pending'=0 /\ receipt'=0 /\ wake'=FALSE
  /\ UNCHANGED <<next,notifyDue,joined>>
SafetyNext ==
  /\ (Admit \/ Complete \/ Notify \/ Take \/ Cancel \/ Close \/ Abandon)
  /\ priorPending'=pending
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
OneCredit == (state="Running")=(pending#0) /\ (receipt=0 \/ receipt=pending)
ExactJoin == last="take" => joined=priorPending
WakeHasReceipt == wake => receipt#0
CancelledKeepsTicket == last="cancel" => pending=priorPending
ClosedEmpty == state="Closed" => pending=0 /\ receipt=0 /\ ~notifyDue /\ ~wake
====
