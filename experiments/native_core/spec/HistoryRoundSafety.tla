---- MODULE HistoryRoundSafety ----
EXTENDS HistoryRoundPhase
VARIABLES previous, hasDraft

SafetyInit == Init /\ previous = state /\ hasDraft = FALSE
SafetyNext ==
  /\ Next
  /\ previous' = state
  /\ hasDraft' = IF event' = "Start" THEN TRUE
                   ELSE IF event' = "Retire" THEN FALSE ELSE hasDraft

SafetySpec == SafetyInit /\ [][SafetyNext]_<<state,event,previous,hasDraft>>

LegalRoundEvent ==
  /\ (event = "Start" => previous = "Idle")
  /\ (event \in {"Update","Advance","Retire"} => previous = "Open")
DraftCoherence == hasDraft = (state = "Open")
====
