---- MODULE DialogueCacheTurnSafety ----
EXTENDS DialoguePhase, Naturals

\* The route has an explicit cache plan. Scope starts on the first
\* successful open; model at most two rounds and either terminal outcome.
VARIABLES scope, rounds, retirements
Vars == <<state, event, scope, rounds, retirements>>
CacheInit == Init /\ scope = "none" /\ rounds = 0 /\ retirements = 0

OpenRound ==
  /\ Next /\ event' = "Open" /\ rounds < 2
  /\ scope \in {"none", "live"}
  /\ scope' = "live" /\ rounds' = rounds + 1 /\ UNCHANGED retirements

RunRound ==
  /\ Next
  /\ event' \in {"Restore", "Restored", "Begin", "RecordOpened", "PrepareRecord",
                 "Prepared", "Join", "DraftReady", "AcceptBatch", "RecordTool",
                 "SaveRound", "RoundSaveJoined", "NextRound", "AcceptDraft",
                 "CloseRecord", "Save"}
  /\ (event' = "Begin" => scope = "none")
  /\ (event' = "SaveRound" => rounds > 0)
  /\ (event' = "NextRound" => rounds < 2)
  /\ UNCHANGED <<scope, rounds, retirements>>

StartRetirement ==
  /\ Next /\ event' \in {"RetireCache", "RetireCacheOnFault"}
  /\ scope = "live"
  /\ scope' = "pending" /\ retirements' = retirements + 1 /\ UNCHANGED rounds

ReceiveRetirement ==
  /\ Next /\ event' \in {"Finish", "Fault"} /\ scope = "pending"
  /\ scope' = "retired" /\ UNCHANGED <<rounds, retirements>>

CacheSpec == CacheInit /\ [][OpenRound \/ RunRound \/ StartRetirement \/ ReceiveRetirement]_Vars

DraftKeepsScope == state = "Draft" => scope = "live"
BatchKeepsScope == state \in {"ToolBatch", "SealingRound", "RoundSettled"} => scope = "live"
NextRoundKeepsScope == event = "NextRound" => scope = "live"
RetirementAfterTerminalChoice ==
  (scope = "pending") <=> state \in {"RetiringCache", "RetiringCacheOnFault"}
ReleaseAfterReceipt == (rounds > 0 /\ state \in {"Ready", "Faulted"}) => scope = "retired"
RetireAtMostOnce == retirements <= 1
====
