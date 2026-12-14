---- MODULE WebSocketBridgeOperationSafety ----
EXTENDS WebSocketBridgeOperation, Naturals
CONSTANT MaxOperations
VARIABLES action, lower, result, issued, taken, cancelled, detached, erased, badBorrow, badQueue
vars == <<state,event,action,lower,result,issued,taken,cancelled,detached,erased,badBorrow,badQueue>>
SafetyInit ==
  /\ Init /\ action = FALSE /\ lower = FALSE /\ result = FALSE
  /\ issued = 0 /\ taken = 0 /\ cancelled = FALSE /\ detached = FALSE /\ erased = FALSE
  /\ badBorrow = FALSE /\ badQueue = FALSE
Queue ==
  /\ ~cancelled /\ ~erased /\ issued < MaxOperations /\ Next /\ event' = "Queue"
  /\ action' = TRUE /\ issued' = issued + 1 /\ badQueue' = cancelled
  /\ UNCHANGED <<lower,result,taken,cancelled,detached,erased,badBorrow>>
Borrow ==
  /\ ~cancelled /\ Next /\ event' = "Borrow"
  /\ action' = FALSE /\ lower' = TRUE /\ badBorrow' = cancelled
  /\ UNCHANGED <<result,issued,taken,cancelled,detached,erased,badQueue>>
CompleteQueued ==
  /\ Next /\ event' = "CompleteQueued"
  /\ action' = FALSE /\ result' = TRUE
  /\ UNCHANGED <<lower,issued,taken,cancelled,detached,erased,badBorrow,badQueue>>
CompleteLower ==
  /\ lower /\ Next /\ event' = "CompleteLower"
  /\ lower' = FALSE /\ result' = TRUE
  /\ UNCHANGED <<action,issued,taken,cancelled,detached,erased,badBorrow,badQueue>>
Take ==
  /\ result /\ Next /\ event' = "Take"
  /\ result' = FALSE /\ taken' = taken + 1
  /\ UNCHANGED <<action,lower,issued,cancelled,detached,erased,badBorrow,badQueue>>
Cancel ==
  /\ ~cancelled /\ cancelled' = TRUE
  /\ UNCHANGED <<state,event,action,lower,result,issued,taken,detached,erased,badBorrow,badQueue>>
Detach ==
  /\ cancelled /\ ~detached /\ state # "Queued"
  /\ detached' = TRUE
  /\ UNCHANGED <<state,event,action,lower,result,issued,taken,cancelled,erased,badBorrow,badQueue>>
Erase ==
  /\ detached /\ ~erased /\ ~lower
  /\ erased' = TRUE
  /\ UNCHANGED <<state,event,action,lower,result,issued,taken,cancelled,detached,badBorrow,badQueue>>
SafetySpec == SafetyInit /\ [][Queue \/ Borrow \/ CompleteQueued \/ CompleteLower \/ Take \/ Cancel \/ Detach \/ Erase]_vars
CreditCoherence == issued - taken = (IF state = "Idle" THEN 0 ELSE 1)
PayloadCoherence == /\ action = (state = "Queued") /\ lower = (state = "Lower") /\ result = (state = "Ready")
EraseAfterLower == erased => (detached /\ ~lower /\ ~action)
NoBorrowAfterCancel == ~badBorrow
NoQueueAfterCancel == ~badQueue
====
