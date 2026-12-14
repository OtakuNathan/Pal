---- MODULE ShapeHookBatchSafety ----
EXTENDS ShapeStreamPhase, Integers
\* The shape owns the transport lifecycle, while a model hook may return
\* several typed observations followed by one semantic terminal.
\* A staged terminal does not grant permission to drop its preceding
\* observations. Cancellation is an explicit discard, not a successful join.
VARIABLES pending, delivered, discarded, extent, physical, success
vars == <<state,event,pending,delivered,discarded,extent,physical,success>>
SafetyInit ==
  /\ Init /\ pending=0 /\ delivered=0 /\ discarded=0 /\ extent=0
  /\ physical=FALSE /\ success=FALSE
Submit ==
  /\ state="Prepared" /\ Next /\ event'="Submit"
  /\ UNCHANGED <<pending,delivered,discarded,extent,physical,success>>
Stage ==
  /\ state="Submitted" /\ Next /\ event'="Stage"
  /\ extent' \in 1..3 /\ pending'=extent'
  /\ UNCHANGED <<delivered,discarded,physical,success>>
Drain ==
  /\ state="TerminalStaged" /\ pending>0
  /\ pending'=pending-1 /\ delivered'=delivered+1
  /\ UNCHANGED <<state,event,discarded,extent,physical,success>>
Physical ==
  /\ state \in {"TerminalStaged","Cancelling"} /\ ~physical
  /\ physical'=TRUE
  /\ UNCHANGED <<state,event,pending,delivered,discarded,extent,success>>
Cancel ==
  /\ state="TerminalStaged" /\ Next /\ event'="Cancel"
  /\ discarded'=discarded+pending /\ pending'=0
  /\ UNCHANGED <<delivered,extent,physical,success>>
Join ==
  /\ state="TerminalStaged" /\ physical /\ pending=0
  /\ Next /\ event'="Join" /\ success'=TRUE
  /\ UNCHANGED <<pending,delivered,discarded,extent,physical>>
JoinCancelled ==
  /\ state="Cancelling" /\ physical /\ Next /\ event'="Join"
  /\ UNCHANGED <<pending,delivered,discarded,extent,physical,success>>
SafetyNext == Submit \/ Stage \/ Drain \/ Physical \/ Cancel \/ Join \/ JoinCancelled
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
ReceiptInventory == pending+delivered+discarded=extent
JoinedAfterReceipts == success => (state="Joined" /\ physical /\ pending=0 /\ delivered=extent /\ discarded=0)
====
