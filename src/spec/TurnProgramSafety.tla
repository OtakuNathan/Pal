---- MODULE TurnProgramSafety ----
EXTENDS TurnProgramPhase, Naturals

CONSTANTS MaxCalls, MaxRound, MaxCompacts
VARIABLES outstanding, published, draft, stopPending, stopLatched,
          calls, answer, round, compacts, releaseSeen, previous, badLaunch, badSealReply, badAdvance,
          finalizing, finalizeSeen, badFinalizationBatch,
          acceptedCount, nextIndex, completedCalls, toolSequence, offeredIndex, offeredSequence, badPosition, badJoinPosition

Active == States \ {"Close", "Released"}
PublishedEffects == {"PresentUpdate", "Invoke", "Seal"}
ContinuationEffects == PublishedEffects \cup {"Reply", "Close"}
vars == <<state, event, outstanding, published, draft, stopPending, stopLatched,
          calls, answer, round, compacts, releaseSeen, previous, badLaunch, badSealReply, badAdvance,
          finalizing, finalizeSeen, badFinalizationBatch,
          acceptedCount, nextIndex, completedCalls, toolSequence, offeredIndex, offeredSequence, badPosition, badJoinPosition>>

SafetyInit ==
  /\ Init
  /\ outstanding = "NONE"
  /\ published = FALSE /\ draft = FALSE
  /\ stopPending = FALSE /\ stopLatched = FALSE
  /\ calls = 0 /\ answer = FALSE /\ round = 1 /\ compacts = 0
  /\ releaseSeen = FALSE /\ previous = state /\ badLaunch = FALSE /\ badSealReply = FALSE /\ badAdvance = FALSE
  /\ finalizing = FALSE /\ finalizeSeen = FALSE /\ badFinalizationBatch = FALSE
  /\ acceptedCount = 0 /\ nextIndex = 0 /\ completedCalls = 0 /\ toolSequence = 0
  /\ offeredIndex = 0 /\ offeredSequence = 0 /\ badPosition = FALSE /\ badJoinPosition = FALSE

Launch ==
  /\ state # "Released" /\ outstanding = "NONE"
  /\ ~stopPending
  /\ (~stopLatched \/ state \in ContinuationEffects)
  /\ outstanding' = state
  /\ previous' = state
  /\ badLaunch' = (stopPending \/ (stopLatched /\ state \notin ContinuationEffects))
  /\ offeredIndex' = IF state = "Invoke" THEN nextIndex ELSE offeredIndex
  /\ offeredSequence' = IF state = "Invoke" THEN toolSequence ELSE offeredSequence
  /\ badPosition' = (state = "Invoke" /\ (nextIndex >= acceptedCount \/ nextIndex + calls # acceptedCount \/ nextIndex > completedCalls))
  /\ UNCHANGED <<state,event,published,draft,stopPending,stopLatched,
                 calls,answer,round,compacts,releaseSeen,badSealReply,badAdvance,finalizing,finalizeSeen,badFinalizationBatch,
                 acceptedCount,nextIndex,completedCalls,toolSequence,badJoinPosition>>

\* Payload branches of an exact joined effect. Bounds abstract round/call
\* inventories; they are not provider or plugin assumptions.
Advance ==
  /\ state \in Active /\ state # "Reply" /\ outstanding = state
  /\ Next /\ event' \notin {"Finish","Release"}
  /\ (state = "Invoke" => calls > 0 /\
       (event' = "CallsReady" => calls > 1) /\ (event' = "SealReady" => calls = 1))
  /\ (state = "PresentUpdate" => (event' = "CallsReady" => calls > 0) /\ (event' = "SealReady" => calls = 0))
  /\ (state = "Seal" => published /\ calls = 0 /\ ~stopPending /\
       (event' = "NextRound" => ~stopLatched /\ ~answer /\ round < MaxRound) /\
       (event' = "ReplyReady" => ~stopLatched /\ answer))
  /\ (state = "Generate" /\ event' = "NeedsCompact" => round < MaxRound)
  /\ (state = "Compact" /\ event' \notin {"ReplyReady","CompactUnchanged"} => compacts < MaxCompacts)
  /\ outstanding' = "NONE"
  /\ published' = IF state = "Accept" THEN TRUE ELSE IF event' = "NextRound" THEN FALSE ELSE published
  /\ draft' = IF event' = "DraftReady" THEN TRUE ELSE IF state = "Accept" THEN FALSE ELSE draft
  /\ stopLatched' = (stopLatched \/ (state = "Accept" /\ stopPending))
  /\ stopPending' = IF state = "Accept" THEN FALSE ELSE stopPending
  /\ IF state = "Accept"
       THEN /\ IF event' = "CallsReady" THEN calls' \in 1..MaxCalls
              ELSE IF event' = "SealReady" THEN calls' = 0 ELSE calls' \in 0..MaxCalls
            /\ IF event' = "SealReady" THEN answer' \in BOOLEAN ELSE answer' = FALSE
       ELSE /\ calls' = IF state = "Invoke" THEN calls - 1 ELSE calls
            /\ answer' = IF event' = "NextRound" THEN FALSE ELSE answer
  /\ (state = "Accept" /\ finalizing => event' = "SealReady" /\ answer')
  /\ finalizing' \in IF state = "Invoke" THEN {finalizing,TRUE} ELSE {finalizing}
  /\ finalizeSeen' = (finalizeSeen \/ finalizing')
  /\ badFinalizationBatch' = (state = "Accept" /\ finalizing /\ (event' # "SealReady" \/ ~answer'))
  /\ acceptedCount' = IF state = "Accept" THEN calls' ELSE acceptedCount
  /\ nextIndex' = IF state = "Accept" THEN 0 ELSE IF state = "Invoke" THEN nextIndex + 1 ELSE nextIndex
  /\ completedCalls' = IF state = "Invoke" THEN completedCalls + 1 ELSE completedCalls
  /\ toolSequence' = IF state = "Invoke" THEN toolSequence + 1 ELSE toolSequence
  /\ badJoinPosition' = (state = "Invoke" /\ (offeredIndex # nextIndex \/ offeredSequence # completedCalls))
  /\ round' = IF event' = "NextRound" \/ (state = "Generate" /\ event' = "NeedsCompact") THEN round + 1 ELSE round
  /\ compacts' = IF state = "Compact" /\ event' \notin {"ReplyReady","CompactUnchanged"} THEN compacts + 1 ELSE compacts
  /\ previous' = state
  /\ badAdvance' = (outstanding # state)
  /\ badSealReply' = (state = "Seal" /\ event' = "ReplyReady" /\ stopLatched)
  /\ UNCHANGED <<releaseSeen,badLaunch,offeredIndex,offeredSequence,badPosition>>

\* Stop after accepted publication retains settling authority. Otherwise a
\* pending effect must join before a close; no successor may be launched.
Stop ==
  /\ state \in Active /\ ~stopPending /\ ~stopLatched
  /\ (published \/ outstanding # "NONE")
  /\ IF published
       THEN /\ stopLatched' = TRUE /\ stopPending' = FALSE
       ELSE /\ stopPending' = TRUE /\ stopLatched' = FALSE
  /\ UNCHANGED <<state,event,outstanding,published,draft,calls,answer,round,
                 compacts,releaseSeen,previous,badLaunch,badSealReply,badAdvance,finalizing,finalizeSeen,badFinalizationBatch,
                 acceptedCount,nextIndex,completedCalls,toolSequence,offeredIndex,offeredSequence,badPosition,badJoinPosition>>

\* Failure/rejected submit, interrupted pre-publication effect, completed
\* reply, or sealed stopped batch establishes the close obligation.
Finish ==
  /\ state \in Active /\ Next /\ event' = "Finish"
  /\ outstanding' = "NONE" /\ stopPending' = FALSE
  /\ previous' = state
  /\ UNCHANGED <<published,draft,stopLatched,calls,answer,round,
                 compacts,releaseSeen,badLaunch,badSealReply,badAdvance,finalizing,finalizeSeen,badFinalizationBatch,
                 acceptedCount,nextIndex,completedCalls,toolSequence,offeredIndex,offeredSequence,badPosition,badJoinPosition>>

\* Release is the matching close receipt or recognised no-open/retained
\* cleanup obligation. It cannot manufacture a new effect.
Release ==
  /\ state = "Close" /\ outstanding \in {"NONE","Close"}
  /\ Next /\ event' = "Release"
  /\ outstanding' = "NONE" /\ releaseSeen' = TRUE /\ previous' = state
  /\ UNCHANGED <<published,draft,stopPending,stopLatched,calls,answer,
                  round,compacts,badLaunch,badSealReply,badAdvance,finalizing,finalizeSeen,badFinalizationBatch,
                 acceptedCount,nextIndex,completedCalls,toolSequence,offeredIndex,offeredSequence,badPosition,badJoinPosition>>

SafetySpec == SafetyInit /\ [][Launch \/ Advance \/ Stop \/ Finish \/ Release]_vars

OwnerTypes ==
  /\ TypeOK
  /\ outstanding \in States \cup {"NONE"}
  /\ published \in BOOLEAN /\ draft \in BOOLEAN
  /\ stopPending \in BOOLEAN /\ stopLatched \in BOOLEAN
  /\ calls \in 0..MaxCalls /\ round \in 1..MaxRound /\ compacts \in 0..MaxCompacts
  /\ finalizing \in BOOLEAN /\ finalizeSeen \in BOOLEAN /\ badFinalizationBatch \in BOOLEAN
  /\ acceptedCount \in 0..MaxCalls /\ nextIndex \in 0..MaxCalls /\ offeredIndex \in 0..MaxCalls
  /\ completedCalls \in 0..(MaxRound * MaxCalls) /\ toolSequence \in 0..(MaxRound * MaxCalls)
  /\ offeredSequence \in 0..(MaxRound * MaxCalls)
  /\ badPosition \in BOOLEAN /\ badJoinPosition \in BOOLEAN
  /\ answer \in BOOLEAN /\ releaseSeen \in BOOLEAN /\ badLaunch \in BOOLEAN /\ badSealReply \in BOOLEAN /\ badAdvance \in BOOLEAN

AcceptedBeforeExecution == state \in PublishedEffects => published
DraftBeforeAccept == state = "Accept" => draft
CallsHaveInventory == state = "Invoke" => calls > 0
SealingHasNoCalls == state = "Seal" => calls = 0
ExactOutstanding == outstanding = "NONE" \/ (outstanding = state /\ state # "Released")
StopAuthority == /\ (stopLatched => published) /\ (stopPending => ~published)
NoLaunchAfterStop == ~badLaunch
NoStoppedSealReply == ~badSealReply
NoUnjoinedAdvance == ~badAdvance
ReleaseByReceipt == /\ (state = "Released" <=> releaseSeen) /\ (releaseSeen => previous = "Close")
NoFinalizationBatch == ~badFinalizationBatch
FinalizationIsSticky == finalizeSeen => finalizing
ExactCallPosition == state \in PublishedEffects => nextIndex + calls = acceptedCount
NoWrongPosition == ~badPosition /\ ~badJoinPosition
ExactToolSequence == toolSequence = completedCalls
====
