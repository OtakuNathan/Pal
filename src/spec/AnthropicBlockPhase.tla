\* GENERATED from anthropic_block_phase.inc -- DO NOT EDIT
\* Extend AnthropicBlockPhase in a separate module for business properties.
---- MODULE AnthropicBlockPhase ----

VARIABLES state, event

States == {"WaitingStart", "BetweenBlocks", "BlockOpen", "Stopped"}
Events == {"Start", "Open", "Delta", "Close", "Abandon", "Metadata", "Stop"}
AllowedTerminals == {"Stopped"}

Init == state = "WaitingStart" /\ event = "NONE"

Next ==
  \/ /\ state = "WaitingStart" /\ state' = "BetweenBlocks" /\ event' = "Start"
  \/ /\ state = "BetweenBlocks" /\ state' = "BlockOpen" /\ event' = "Open"
  \/ /\ state = "BlockOpen" /\ state' = "BlockOpen" /\ event' = "Delta"
  \/ /\ state = "BlockOpen" /\ state' = "BetweenBlocks" /\ event' = "Close"
  \/ /\ state = "BlockOpen" /\ state' = "BetweenBlocks" /\ event' = "Abandon"
  \/ /\ state = "BetweenBlocks" /\ state' = "BetweenBlocks" /\ event' = "Metadata"
  \/ /\ state = "BetweenBlocks" /\ state' = "Stopped" /\ event' = "Stop"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
