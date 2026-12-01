---- MODULE ModelHostDrainSafety ----
EXTENDS ModelHostStreamPhase
VARIABLES drain, waiter, lower, onStack, reclaimed
vars == <<state,event,drain,waiter,lower,onStack,reclaimed>>
SafetyInit ==
  /\ Init /\ drain=FALSE /\ waiter=FALSE /\ lower=FALSE
  /\ onStack=FALSE /\ reclaimed=FALSE
Publish ==
  /\ state="Prepared" /\ Next /\ event'="Publish" /\ lower'=TRUE
  /\ UNCHANGED <<drain,waiter,onStack,reclaimed>>
BeginPull ==
  /\ state="Open" /\ ~drain /\ ~onStack /\ Next /\ event'="BeginPull"
  /\ UNCHANGED <<drain,waiter,lower,onStack,reclaimed>>
StartDrain ==
  /\ state \in {"Open","Pulling"} /\ ~drain /\ ~onStack
  /\ drain'=TRUE /\ waiter'=(state="Pulling")
  /\ UNCHANGED <<state,event,lower,onStack,reclaimed>>
PullReceipt ==
  /\ state="Pulling" /\ Next /\ event'="PullJoined" /\ onStack'=TRUE
  /\ waiter'=FALSE
  /\ UNCHANGED <<drain,lower,reclaimed>>
ReturnCallback ==
  /\ onStack /\ onStack'=FALSE
  /\ UNCHANGED <<state,event,drain,waiter,lower,reclaimed>>
BeginClose ==
  /\ state="Open" /\ drain /\ ~waiter /\ ~onStack /\ Next /\ event'="BeginClose"
  /\ UNCHANGED <<drain,waiter,lower,onStack,reclaimed>>
CloseReceipt ==
  /\ state="Closing" /\ Next /\ event'="Join" /\ lower'=FALSE /\ onStack'=TRUE
  /\ UNCHANGED <<drain,waiter,reclaimed>>
Reclaim ==
  /\ state="Closed" /\ ~onStack /\ ~reclaimed /\ reclaimed'=TRUE
  /\ UNCHANGED <<state,event,drain,waiter,lower,onStack>>
SafetyNext == Publish \/ BeginPull \/ StartDrain \/ PullReceipt \/ ReturnCallback \/ BeginClose \/ CloseReceipt \/ Reclaim
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
WaiterExact == waiter = (drain /\ state="Pulling")
ProviderPin == lower = (state \in {"Open","Pulling","Closing"})
CloseOffStack == state="Closing" => ~onStack
ReclaimOffStack == reclaimed => state="Closed" /\ ~onStack /\ ~lower
====
