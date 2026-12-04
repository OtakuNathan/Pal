\* GENERATED from model_socket_stream_phase.inc -- DO NOT EDIT
\* Extend ModelSocketStreamPhase in a separate module for business properties.
---- MODULE ModelSocketStreamPhase ----

VARIABLES state, event

States == {"Prepared", "Opening", "Probing", "ReadyToSend", "Sending", "ReadyToReceive", "Receiving", "TerminalStaged", "CancelPending", "CancelReady", "Joined"}
Events == {"BeginOpen", "BeginProbe", "ProbeJoined", "ProbeMiss", "OpenJoined", "BeginSend", "SendJoined", "BeginReceive", "MessageJoined", "Stage", "Retry", "Fail", "Cancel", "Join"}
AllowedTerminals == {"Joined"}

Init == state = "Prepared" /\ event = "NONE"

Next ==
  \/ /\ state = "Prepared" /\ state' = "Opening" /\ event' = "BeginOpen"
  \/ /\ state = "Prepared" /\ state' = "Probing" /\ event' = "BeginProbe"
  \/ /\ state = "Probing" /\ state' = "ReadyToSend" /\ event' = "ProbeJoined"
  \/ /\ state = "Probing" /\ state' = "Prepared" /\ event' = "ProbeMiss"
  \/ /\ state = "Opening" /\ state' = "ReadyToSend" /\ event' = "OpenJoined"
  \/ /\ state = "ReadyToSend" /\ state' = "Sending" /\ event' = "BeginSend"
  \/ /\ state = "Sending" /\ state' = "ReadyToReceive" /\ event' = "SendJoined"
  \/ /\ state = "ReadyToReceive" /\ state' = "Receiving" /\ event' = "BeginReceive"
  \/ /\ state = "Receiving" /\ state' = "ReadyToReceive" /\ event' = "MessageJoined"
  \/ /\ state = "Receiving" /\ state' = "TerminalStaged" /\ event' = "Stage"
  \/ /\ state = "Receiving" /\ state' = "ReadyToSend" /\ event' = "Retry"
  \/ /\ state = "Prepared" /\ state' = "Joined" /\ event' = "Fail"
  \/ /\ state = "Opening" /\ state' = "Joined" /\ event' = "Fail"
  \/ /\ state = "Probing" /\ state' = "Joined" /\ event' = "Fail"
  \/ /\ state = "Sending" /\ state' = "Joined" /\ event' = "Fail"
  \/ /\ state = "Receiving" /\ state' = "Joined" /\ event' = "Fail"
  \/ /\ state = "Opening" /\ state' = "CancelPending" /\ event' = "Cancel"
  \/ /\ state = "Probing" /\ state' = "CancelPending" /\ event' = "Cancel"
  \/ /\ state = "Sending" /\ state' = "CancelPending" /\ event' = "Cancel"
  \/ /\ state = "Receiving" /\ state' = "CancelPending" /\ event' = "Cancel"
  \/ /\ state = "CancelPending" /\ state' = "CancelPending" /\ event' = "Cancel"
  \/ /\ state = "CancelPending" /\ state' = "Joined" /\ event' = "Join"
  \/ /\ state = "Prepared" /\ state' = "CancelReady" /\ event' = "Cancel"
  \/ /\ state = "ReadyToSend" /\ state' = "CancelReady" /\ event' = "Cancel"
  \/ /\ state = "ReadyToReceive" /\ state' = "CancelReady" /\ event' = "Cancel"
  \/ /\ state = "TerminalStaged" /\ state' = "CancelReady" /\ event' = "Cancel"
  \/ /\ state = "CancelReady" /\ state' = "CancelReady" /\ event' = "Cancel"
  \/ /\ state = "Prepared" /\ state' = "Joined" /\ event' = "Join"
  \/ /\ state = "ReadyToSend" /\ state' = "Joined" /\ event' = "Join"
  \/ /\ state = "ReadyToReceive" /\ state' = "Joined" /\ event' = "Join"
  \/ /\ state = "TerminalStaged" /\ state' = "Joined" /\ event' = "Join"
  \/ /\ state = "CancelReady" /\ state' = "Joined" /\ event' = "Join"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
