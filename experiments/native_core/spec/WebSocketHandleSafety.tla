---- MODULE WebSocketHandleSafety ----
EXTENDS WebSocketHandlePhase, Naturals

CONSTANT MaxHandles
VARIABLES handles, anchor, permission, released, badClose
vars == <<state,event,handles,anchor,permission,released,badClose>>
SafetyInit == Init /\ handles = 0 /\ anchor = FALSE /\ permission = FALSE /\ released = 0 /\ badClose = FALSE
Acquire ==
  /\ Next /\ event' = "Acquire"
  /\ handles' = 1 /\ anchor' = TRUE
  /\ UNCHANGED <<permission,released,badClose>>
Add ==
  /\ handles < MaxHandles /\ Next /\ event' = "Add"
  /\ handles' = handles + 1
  /\ UNCHANGED <<anchor,permission,released,badClose>>
Ready ==
  /\ handles >= 3 /\ Next /\ event' = "Ready"
  /\ UNCHANGED <<handles,anchor,permission,released,badClose>>
PermitClose ==
  /\ state = "Live" /\ ~permission /\ permission' = TRUE
  /\ UNCHANGED <<state,event,handles,anchor,released,badClose>>
BeginClose ==
  /\ (state = "Initializing" \/ permission) /\ Next /\ event' = "BeginClose"
  /\ badClose' = (state = "Live" /\ ~permission)
  /\ UNCHANGED <<handles,anchor,permission,released>>
CloseHandle ==
  /\ handles > 1 /\ Next /\ event' = "CloseHandle"
  /\ handles' = handles - 1
  /\ UNCHANGED <<anchor,permission,released,badClose>>
LastClose ==
  /\ handles = 1 /\ Next /\ event' = "LastClose"
  /\ handles' = handles - 1 /\ anchor' = FALSE /\ released' = released + 1
  /\ UNCHANGED <<permission,badClose>>
Refuse ==
  /\ Next /\ event' = "Refuse"
  /\ UNCHANGED <<handles,anchor,permission,released,badClose>>
SafetySpec == SafetyInit /\ [][Acquire \/ Add \/ Ready \/ PermitClose \/ BeginClose \/ CloseHandle \/ LastClose \/ Refuse]_vars
AnchorCoherence == anchor = (state \in {"Initializing","Live","Draining"})
HandleCoherence == /\ handles \in 0..MaxHandles /\ anchor = (handles > 0)
JoinAfterLastHandle == state = "Joined" => (handles = 0 /\ ~anchor)
OneAnchorRelease == released \in 0..1
CloseAfterPermission == ~badClose
====
