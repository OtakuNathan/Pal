---- MODULE WebSocketBridgeEntrySafety ----
EXTENDS WebSocketBridgeEntry
VARIABLES requested, transport, config, detached
vars == <<state,event,requested,transport,config,detached>>
SafetyInit == Init /\ requested = FALSE /\ transport = FALSE /\ config = TRUE /\ detached = FALSE
OpenTransport ==
  /\ state = "Open" /\ config
  /\ transport' = TRUE /\ config' = FALSE
  /\ UNCHANGED <<state,event,requested,detached>>
Cancel ==
  /\ Next /\ event' = "Cancel"
  /\ requested' = TRUE
  /\ UNCHANGED <<transport,config,detached>>
Detach ==
  /\ Next /\ event' = "Detach"
  /\ transport' = FALSE /\ config' = FALSE /\ detached' = TRUE
  /\ UNCHANGED requested
SafetySpec == SafetyInit /\ [][OpenTransport \/ Cancel \/ Detach]_vars
CancelAuthority == requested = (state # "Open")
DetachCoherence == detached = (state = "Detached")
DetachedNoTransport == detached => (~transport /\ ~config /\ requested)
====
