---- MODULE CompactRunSafety ----
EXTENDS CompactRunPhase

VARIABLE previous

SafetyInit == Init /\ previous = state
SafetyNext == Next /\ previous' = state
SafetySpec == SafetyInit /\ [][SafetyNext]_<<state,event,previous>>

OneWinner == previous \in AllowedTerminals => state = previous
CommitFromReady == event = "Commit" => previous = "Ready" /\ state = "Committed"
CandidateOnce == event = "MarkReady" => previous = "Running" /\ state = "Ready"
====
