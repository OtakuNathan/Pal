\* GENERATED from hub_phase.inc -- DO NOT EDIT
\* Extend ChannelHubPhase in a separate module for business properties.
---- MODULE ChannelHubPhase ----

VARIABLES state, event

States == {"Absent", "Discovered", "Transitioning", "Draining", "Attached", "Detached", "Degraded", "Removing"}
Events == {"Discover", "RequestPublish", "Withdraw", "BeginTransition", "RegisterTransport", "BeginDrain", "DrainComplete", "TransitionFailed", "DetachComplete", "RollbackTransport", "TransportRemoved", "BeginRemove", "RemoveComplete"}
AllowedTerminals == {}

Init == state = "Absent" /\ event = "NONE"

Next ==
  \/ /\ state = "Absent" /\ state' = "Discovered" /\ event' = "Discover"
  \/ /\ state = "Discovered" /\ state' = "Discovered" /\ event' = "RequestPublish"
  \/ /\ state = "Transitioning" /\ state' = "Transitioning" /\ event' = "RequestPublish"
  \/ /\ state = "Draining" /\ state' = "Draining" /\ event' = "RequestPublish"
  \/ /\ state = "Attached" /\ state' = "Attached" /\ event' = "RequestPublish"
  \/ /\ state = "Detached" /\ state' = "Detached" /\ event' = "RequestPublish"
  \/ /\ state = "Degraded" /\ state' = "Degraded" /\ event' = "RequestPublish"
  \/ /\ state = "Discovered" /\ state' = "Discovered" /\ event' = "Withdraw"
  \/ /\ state = "Transitioning" /\ state' = "Transitioning" /\ event' = "Withdraw"
  \/ /\ state = "Draining" /\ state' = "Draining" /\ event' = "Withdraw"
  \/ /\ state = "Attached" /\ state' = "Attached" /\ event' = "Withdraw"
  \/ /\ state = "Detached" /\ state' = "Detached" /\ event' = "Withdraw"
  \/ /\ state = "Degraded" /\ state' = "Degraded" /\ event' = "Withdraw"
  \/ /\ state = "Discovered" /\ state' = "Transitioning" /\ event' = "BeginTransition"
  \/ /\ state = "Transitioning" /\ state' = "Transitioning" /\ event' = "BeginTransition"
  \/ /\ state = "Draining" /\ state' = "Transitioning" /\ event' = "BeginTransition"
  \/ /\ state = "Attached" /\ state' = "Transitioning" /\ event' = "BeginTransition"
  \/ /\ state = "Detached" /\ state' = "Transitioning" /\ event' = "BeginTransition"
  \/ /\ state = "Degraded" /\ state' = "Transitioning" /\ event' = "BeginTransition"
  \/ /\ state = "Transitioning" /\ state' = "Transitioning" /\ event' = "RegisterTransport"
  \/ /\ state = "Transitioning" /\ state' = "Draining" /\ event' = "BeginDrain"
  \/ /\ state = "Draining" /\ state' = "Attached" /\ event' = "DrainComplete"
  \/ /\ state = "Discovered" /\ state' = "Degraded" /\ event' = "TransitionFailed"
  \/ /\ state = "Transitioning" /\ state' = "Degraded" /\ event' = "TransitionFailed"
  \/ /\ state = "Draining" /\ state' = "Degraded" /\ event' = "TransitionFailed"
  \/ /\ state = "Detached" /\ state' = "Degraded" /\ event' = "TransitionFailed"
  \/ /\ state = "Degraded" /\ state' = "Degraded" /\ event' = "TransitionFailed"
  \/ /\ state = "Transitioning" /\ state' = "Detached" /\ event' = "DetachComplete"
  \/ /\ state = "Transitioning" /\ state' = "Draining" /\ event' = "RollbackTransport"
  \/ /\ state = "Discovered" /\ state' = "Detached" /\ event' = "TransportRemoved"
  \/ /\ state = "Transitioning" /\ state' = "Transitioning" /\ event' = "TransportRemoved"
  \/ /\ state = "Draining" /\ state' = "Detached" /\ event' = "TransportRemoved"
  \/ /\ state = "Attached" /\ state' = "Detached" /\ event' = "TransportRemoved"
  \/ /\ state = "Detached" /\ state' = "Detached" /\ event' = "TransportRemoved"
  \/ /\ state = "Degraded" /\ state' = "Detached" /\ event' = "TransportRemoved"
  \/ /\ state = "Discovered" /\ state' = "Removing" /\ event' = "BeginRemove"
  \/ /\ state = "Transitioning" /\ state' = "Removing" /\ event' = "BeginRemove"
  \/ /\ state = "Draining" /\ state' = "Removing" /\ event' = "BeginRemove"
  \/ /\ state = "Attached" /\ state' = "Removing" /\ event' = "BeginRemove"
  \/ /\ state = "Detached" /\ state' = "Removing" /\ event' = "BeginRemove"
  \/ /\ state = "Degraded" /\ state' = "Removing" /\ event' = "BeginRemove"
  \/ /\ state = "Removing" /\ state' = "Absent" /\ event' = "RemoveComplete"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
