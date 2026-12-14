---- MODULE WebSocketOperationSafety ----
EXTENDS WebSocketOperationPhase, Naturals

CONSTANT MaxOperations
VARIABLES pin, action, result, started, stopping, issued, delivered, invalidReserve
vars == <<state,event,pin,action,result,started,stopping,issued,delivered,invalidReserve>>
SafetyInit ==
  /\ Init /\ pin = FALSE /\ action = FALSE /\ result = FALSE /\ started = FALSE
  /\ stopping = FALSE /\ issued = 0 /\ delivered = 0 /\ invalidReserve = FALSE
Reserve ==
  /\ ~stopping /\ issued < MaxOperations /\ Next /\ event' = "Reserve"
  /\ pin' = TRUE /\ action' = TRUE /\ result' = FALSE /\ started' = FALSE
  /\ issued' = issued + 1 /\ invalidReserve' = stopping
  /\ UNCHANGED <<stopping,delivered>>
Start ==
  /\ ~stopping /\ Next /\ event' = "Start"
  /\ started' = TRUE
  /\ UNCHANGED <<pin,action,result,stopping,issued,delivered,invalidReserve>>
Finish ==
  /\ Next /\ event' = "Finish"
  /\ action' = FALSE /\ result' = TRUE
  /\ UNCHANGED <<pin,started,stopping,issued,delivered,invalidReserve>>
Deliver ==
  /\ result /\ pin /\ Next /\ event' = "Deliver"
  /\ pin' = FALSE /\ result' = FALSE /\ started' = FALSE
  /\ delivered' = delivered + 1
  /\ UNCHANGED <<action,stopping,issued,invalidReserve>>
Stop ==
  /\ ~stopping /\ stopping' = TRUE
  /\ UNCHANGED <<state,event,pin,action,result,started,issued,delivered,invalidReserve>>
Retire ==
  /\ stopping /\ Next /\ event' = "Retire"
  /\ UNCHANGED <<pin,action,result,started,stopping,issued,delivered,invalidReserve>>
SafetySpec == SafetyInit /\ [][Reserve \/ Start \/ Finish \/ Deliver \/ Stop \/ Retire]_vars
CreditCoherence == issued - delivered = (IF state \in {"Reserved","Active","Ready"} THEN 1 ELSE 0)
PinCoherence == pin = (state \in {"Reserved","Active","Ready"})
PayloadCoherence == /\ action = (state \in {"Reserved","Active"}) /\ result = (state = "Ready")
StartBeforeActive == state = "Active" => started
RetireAfterStop == state = "Retired" => (stopping /\ ~pin /\ issued = delivered)
NoReserveAfterStop == ~invalidReserve
====
