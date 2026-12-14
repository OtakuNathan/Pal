---- MODULE WebSocketChunkSendSafety ----
EXTENDS WebSocketOperationPhase, Naturals
CONSTANTS Chunks, Bytes
VARIABLES index, offset, consumed, released, success, stopped, used
vars == <<state,event,index,offset,consumed,released,success,stopped,used>>
Ids == 1..Chunks
SafetyInit ==
  /\ Init /\ index = 1 /\ offset = 0
  /\ consumed = {} /\ released = {}
  /\ success = FALSE /\ stopped = FALSE /\ used = FALSE
Reserve ==
  /\ ~used /\ ~stopped /\ Next /\ event' = "Reserve"
  /\ used' = TRUE
  /\ UNCHANGED <<index,offset,consumed,released,success,stopped>>
Start ==
  /\ ~stopped /\ Next /\ event' = "Start"
  /\ UNCHANGED <<index,offset,consumed,released,success,stopped,used>>
Progress ==
  /\ state = "Active" /\ ~stopped /\ index \in Ids /\ offset < Bytes
  /\ offset' \in (offset+1)..Bytes
  /\ UNCHANGED <<state,event,index,consumed,released,success,stopped,used>>
Release ==
  /\ state = "Active" /\ ~stopped /\ index \in Ids /\ offset = Bytes
  /\ consumed' = IF offset = Bytes THEN consumed \cup {index} ELSE consumed
  /\ released' = released \cup {index}
  /\ index' = index+1 /\ offset' = 0
  /\ UNCHANGED <<state,event,success,stopped,used>>
FinishSuccess ==
  /\ state = "Active" /\ ~stopped /\ index = Chunks+1 /\ Next /\ event' = "Finish"
  /\ success' = TRUE
  /\ UNCHANGED <<index,offset,consumed,released,stopped,used>>
FinishFailure ==
  /\ Next /\ event' = "Finish"
  /\ success' = FALSE
  /\ UNCHANGED <<index,offset,consumed,released,stopped,used>>
Deliver ==
  /\ Next /\ event' = "Deliver"
  /\ UNCHANGED <<index,offset,consumed,released,success,stopped,used>>
Stop ==
  /\ ~stopped /\ stopped' = TRUE
  /\ UNCHANGED <<state,event,index,offset,consumed,released,success,used>>
Retire ==
  /\ stopped /\ Next /\ event' = "Retire"
  /\ UNCHANGED <<index,offset,consumed,released,success,stopped,used>>
SafetyNext == Reserve \/ Start \/ Progress \/ Release \/ FinishSuccess \/ FinishFailure \/ Deliver \/ Stop \/ Retire
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
ReleasedConsumed == released \subseteq consumed
ExactPrefix == released = 1..(index-1)
SuccessExact == success => consumed = Ids
Bounds == index \in 1..(Chunks+1) /\ offset \in 0..Bytes
====
