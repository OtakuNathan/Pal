---- MODULE DialogueToolBatchSafety ----
EXTENDS DialoguePhase, Naturals, Sequences
\* Bounded safety model for DialogueOwner multi-round tool batches.
\* Models exact batch acceptance, sequential tool recording, rollback,
\* round sealing, next-round transition, and finalization prohibition.
VARIABLES round, expected, recorded, batchRound, finalizing, acceptedAnswer, toolsEnabled, last
VARIABLES decided, pendingEchoes, fenced
MaxRounds == 2
MaxCalls == 2
owner == <<state,event,round,expected,recorded,batchRound,finalizing,acceptedAnswer,toolsEnabled,last>>
vars == <<owner,decided,pendingEchoes,fenced>>

ToolInit ==
  /\ Init /\ round=0 /\ expected=0 /\ recorded=0
  /\ batchRound=FALSE /\ finalizing=FALSE /\ acceptedAnswer=FALSE /\ toolsEnabled=FALSE /\ last="init"

BootRestore ==
  /\ state="Boot" /\ Next /\ event'="Restore" /\ last'="restore"
  /\ UNCHANGED <<round,expected,recorded,batchRound,finalizing,acceptedAnswer,toolsEnabled>>
BootReady ==
  /\ state="Restoring" /\ Next /\ event'="Restored" /\ last'="ready"
  /\ UNCHANGED <<round,expected,recorded,batchRound,finalizing,acceptedAnswer,toolsEnabled>>

StartTurn ==
  /\ state="Ready" /\ Next /\ event'="Begin"
  /\ round'=0 /\ expected'=0 /\ recorded'=0 /\ batchRound'=FALSE /\ finalizing'=FALSE /\ acceptedAnswer'=FALSE
  /\ toolsEnabled' \in BOOLEAN /\ last'="begin"
RecordOpened ==
  /\ state="OpeningRecord" /\ Next /\ event'="RecordOpened" /\ last'="opened"
  /\ UNCHANGED <<round,expected,recorded,batchRound,finalizing,acceptedAnswer,toolsEnabled>>
Preflight ==
  /\ state \in {"OpenedRecord","OpeningSettled"} /\ Next /\ event'="PrepareRecord" /\ last'="preflight"
  /\ UNCHANGED <<round,expected,recorded,batchRound,finalizing,acceptedAnswer,toolsEnabled>>
Prepared ==
  /\ state="Preparing" /\ Next /\ event'="Prepared" /\ last'="prepared"
  /\ UNCHANGED <<round,expected,recorded,batchRound,finalizing,acceptedAnswer,toolsEnabled>>
OpenStream ==
  /\ state="Prepared" /\ Next /\ event'="Open" /\ last'="open"
  /\ UNCHANGED <<round,expected,recorded,batchRound,finalizing,acceptedAnswer,toolsEnabled>>
JoinStream ==
  /\ state="Opening" /\ Next /\ event'="Join" /\ last'="join"
  /\ UNCHANGED <<round,expected,recorded,batchRound,finalizing,acceptedAnswer,toolsEnabled>>
DraftReady ==
  /\ state="Joining" /\ Next /\ event'="DraftReady" /\ last'="draft"
  /\ UNCHANGED <<round,expected,recorded,batchRound,finalizing,acceptedAnswer,toolsEnabled>>

AcceptAnswer ==
  /\ state="Draft" /\ Next /\ event'="AcceptDraft"
  /\ expected'=0 /\ recorded'=0 /\ batchRound'=FALSE /\ acceptedAnswer'=TRUE /\ last'="accept-answer"
  /\ UNCHANGED <<round,finalizing,toolsEnabled>>

AcceptBatch ==
  /\ state="Draft" /\ toolsEnabled /\ ~finalizing /\ Next /\ event'="AcceptBatch"
  /\ \E n \in 1..MaxCalls: expected'=n
  /\ recorded'=0 /\ batchRound'=TRUE /\ acceptedAnswer'=FALSE /\ last'="accept-batch"
  /\ UNCHANGED <<round,finalizing,toolsEnabled>>

RecordToolOk ==
  /\ state="ToolBatch" /\ recorded < expected /\ Next /\ event'="RecordTool"
  /\ recorded'=recorded+1 /\ finalizing' \in {finalizing, TRUE} /\ last'="record-tool"
  /\ UNCHANGED <<round,expected,batchRound,acceptedAnswer,toolsEnabled>>

RecordToolRollback ==
  /\ state="ToolBatch" /\ recorded < expected
  /\ last'="rollback-tool"
  /\ UNCHANGED <<state,event,round,expected,recorded,batchRound,finalizing,acceptedAnswer,toolsEnabled>>

SealBatchSave ==
  /\ state="ToolBatch" /\ batchRound /\ expected > 0 /\ recorded=expected /\ Next /\ event'="SaveRound"
  /\ last'="seal-batch"
  /\ UNCHANGED <<round,expected,recorded,batchRound,finalizing,acceptedAnswer,toolsEnabled>>
SealBatchQueue ==
  /\ state="ToolBatch" /\ batchRound /\ expected > 0 /\ recorded=expected /\ Next /\ event'="QueueRound"
  /\ last'="seal-batch-queued"
  /\ UNCHANGED <<round,expected,recorded,batchRound,finalizing,acceptedAnswer,toolsEnabled>>
SealBatchRefused ==
  /\ state="ToolBatch" /\ batchRound /\ expected > 0 /\ recorded=expected /\ Next /\ event'="RoundSaveRefused"
  /\ last'="seal-batch-refused"
  /\ UNCHANGED <<round,expected,recorded,batchRound,finalizing,acceptedAnswer,toolsEnabled>>
SealAnswerSave ==
  /\ state="ClosingRecord" /\ acceptedAnswer /\ ~batchRound /\ Next /\ event'="SaveRound"
  /\ last'="seal-answer"
  /\ UNCHANGED <<round,expected,recorded,batchRound,finalizing,acceptedAnswer,toolsEnabled>>
SealJoined ==
  /\ state="SealingRound" /\ Next /\ event'="RoundSaveJoined" /\ last'="seal-joined"
  /\ UNCHANGED <<round,expected,recorded,batchRound,finalizing,acceptedAnswer,toolsEnabled>>

AdvanceRound ==
  /\ state="RoundSettled" /\ batchRound /\ round < MaxRounds /\ Next /\ event'="NextRound"
  /\ round'=round+1 /\ expected'=0 /\ recorded'=0 /\ batchRound'=FALSE /\ last'="next-round"
  /\ UNCHANGED <<finalizing,acceptedAnswer,toolsEnabled>>
AdvanceQueuedRound ==
  /\ state="RoundQueued" /\ batchRound /\ round < MaxRounds /\ Next /\ event'="NextRound"
  /\ round'=round+1 /\ expected'=0 /\ recorded'=0 /\ batchRound'=FALSE /\ last'="next-round"
  /\ UNCHANGED <<finalizing,acceptedAnswer,toolsEnabled>>

AbortBatch ==
  /\ state="ToolBatch" /\ Next /\ event'="CloseRecord"
  /\ batchRound'=FALSE /\ last'="abort-batch"
  /\ UNCHANGED <<round,expected,recorded,finalizing,acceptedAnswer,toolsEnabled>>

SaveTurn ==
  /\ state \in {"ClosingRecord","RoundSettled","RoundQueued"} /\ Next /\ event'="Save" /\ last'="save-turn"
  /\ UNCHANGED <<round,expected,recorded,batchRound,finalizing,acceptedAnswer,toolsEnabled>>
FinishTurn ==
  /\ state="Saving" /\ Next /\ event'="Finish"
  /\ round'=0 /\ expected'=0 /\ recorded'=0 /\ batchRound'=FALSE /\ finalizing'=FALSE /\ acceptedAnswer'=FALSE /\ last'="finish"
  /\ UNCHANGED <<toolsEnabled>>
CloseOwner ==
  /\ state="Ready" /\ Next /\ event'="Close" /\ last'="close"
  /\ UNCHANGED <<round,expected,recorded,batchRound,finalizing,acceptedAnswer,toolsEnabled>>

ToolNext ==
  \/ BootRestore \/ BootReady \/ StartTurn \/ RecordOpened \/ Preflight \/ Prepared
  \/ OpenStream \/ JoinStream \/ DraftReady
  \/ AcceptAnswer \/ AcceptBatch \/ RecordToolOk \/ RecordToolRollback
  \/ SealBatchSave \/ SealBatchQueue \/ SealBatchRefused \/ SealAnswerSave \/ SealJoined
  \/ AdvanceRound \/ AdvanceQueuedRound \/ AbortBatch \/ SaveTurn \/ FinishTurn \/ CloseOwner

\* Monitor the existing RecordTool edge. Every settled slot gets one local
\* decision (skip, refuse, or enqueue). Delivery may lag across rounds.
\* One turn, two pending frames. Forget unconsumed frames on retirement.
EchoStep ==
  /\ decided' = CASE last'="record-tool" -> decided+1
                  [] last' \in {"begin","finish","next-round"} -> 0
                  [] OTHER -> decided
  /\ fenced' = IF last'="next-round" THEN decided=expected ELSE fenced
  /\ IF last'="finish" THEN pendingEchoes'= <<>>
     ELSE \/ UNCHANGED pendingEchoes
          \/ /\ last'="record-tool" /\ Len(pendingEchoes)<2
             /\ pendingEchoes'=Append(pendingEchoes, <<round, recorded+1>>)

ConsumeEcho ==
  /\ Len(pendingEchoes)>0 /\ pendingEchoes'=Tail(pendingEchoes)
  /\ UNCHANGED <<owner,decided,fenced>>

ToolSpec == (ToolInit /\ decided=0 /\ pendingEchoes= <<>> /\ fenced=TRUE)
            /\ [][(ToolNext /\ EchoStep) \/ ConsumeEcho]_vars

EchoAfterCommit ==
  \A i \in 1..Len(pendingEchoes):
    LET item == pendingEchoes[i] IN
      /\ item[1]<round \/ (item[1]=round /\ item[2]<=recorded)
      /\ i>1 => LET prev == pendingEchoes[i-1] IN
                  prev[1]<item[1] \/ (prev[1]=item[1] /\ prev[2]<item[2])
NextContentAfterDecisions == fenced=TRUE

BatchNeedsTools == (state="ToolBatch" \/ last="accept-batch") => toolsEnabled
NoBatchInFinalization == last="accept-batch" => ~finalizing
SequentialBound == recorded <= expected /\ (state="ToolBatch" => expected > 0)
SealNeedsCompleteBatch == (last \in {"seal-batch","seal-batch-queued","seal-batch-refused"}) => (batchRound /\ expected > 0 /\ recorded=expected)
NextRoundNeedsSettledBatch == (last="next-round") => (round > 0 /\ ~acceptedAnswer)
====
