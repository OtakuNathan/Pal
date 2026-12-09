\* GENERATED from memory_swap_background_phase.inc -- DO NOT EDIT
\* Extend MemorySwapBackgroundPhase in a separate module for business properties.
---- MODULE MemorySwapBackgroundPhase ----

VARIABLES state, event

States == {"Idle", "Launching", "Running", "PausePending", "PauseWork", "StopLaunching", "StopPending", "StopWork"}
Events == {"Begin", "Continue", "Terminal", "Pause", "Stop", "Joined"}
AllowedTerminals == {}

Init == state = "Idle" /\ event = "NONE"

Next ==
  \/ /\ state = "Idle" /\ state' = "Launching" /\ event' = "Begin"
  \/ /\ state = "Launching" /\ state' = "Running" /\ event' = "Continue"
  \/ /\ state = "Launching" /\ state' = "Idle" /\ event' = "Terminal"
  \/ /\ state = "Launching" /\ state' = "StopLaunching" /\ event' = "Stop"
  \/ /\ state = "Running" /\ state' = "Running" /\ event' = "Continue"
  \/ /\ state = "Running" /\ state' = "Idle" /\ event' = "Terminal"
  \/ /\ state = "Running" /\ state' = "PausePending" /\ event' = "Pause"
  \/ /\ state = "Running" /\ state' = "StopPending" /\ event' = "Stop"
  \/ /\ state = "PausePending" /\ state' = "PauseWork" /\ event' = "Joined"
  \/ /\ state = "PauseWork" /\ state' = "Idle" /\ event' = "Terminal"
  \/ /\ state = "StopLaunching" /\ state' = "StopWork" /\ event' = "Continue"
  \/ /\ state = "StopLaunching" /\ state' = "Idle" /\ event' = "Terminal"
  \/ /\ state = "StopPending" /\ state' = "StopWork" /\ event' = "Continue"
  \/ /\ state = "StopPending" /\ state' = "Idle" /\ event' = "Terminal"
  \/ /\ state = "StopWork" /\ state' = "Idle" /\ event' = "Terminal"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
