---- MODULE TurnProgramSafety ----
EXTENDS TurnProgramPhase, Naturals

CONSTANTS MaxCalls, MaxRound, MaxCompacts
VARIABLES outstanding, published, draft, stopPending, stopLatched,
          calls, answer, round, compacts, releaseSeen, previous, badLaunch, badSealReply, badAdvance,
          finalizing, finalizeSeen, badFinalizationBatch

Active == States \ {"Close", "Released"}
PublishedEffects == {"PresentUpdate", "Invoke", "Seal"}
ContinuationEffects == PublishedEffects \cup {"Reply", "Close"}
vars == <<state, event, outstanding, published, draft, stopPending, stopLatched,
          calls, answer, round, compacts, releaseSeen, previous, badLaunch, badSealReply, badAdvance,
          finalizing, finalizeSeen, badFinalizationBatch>>

SafetyInit ==
  /\ Init
  /\ outstanding = "NONE"
  /\ published = FALSE /\ draft = FALSE
  /\ stopPending = FALSE /\ stopLatched = FALSE
  /\ calls = 0 /\ answer = FALSE /\ round = 1 /\ compacts = 0
  /\ releaseSeen = FALSE /\ previous = state /\ badLaunch = FALSE /\ badSealReply = FALSE /\ badAdvance = FALSE
  /\ finalizing = FALSE /\ finalizeSeen = FALSE /\ badFinalizationBatch = FALSE

Launch ==
  /\ state # "Released" /\ outstanding = "NONE"
  /\ ~stopPending
  /\ (~stopLatched \/ state \in ContinuationEffects)
  /\ outstanding' = state
  /\ previous' = state
  /\ badLaunch' = (stopPending \/ (stopLatched /\ state \notin ContinuationEffects))
  /\ UNCHANGED <<state,event,published,draft,stopPending,stopLatched,
                 calls,answer,round,compacts,releaseSeen,badSealReply,badAdvance,finalizing,finalizeSeen,badFinalizationBatch>>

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
  /\ (state = "Compact" /\ event' # "ReplyReady" => compacts < MaxCompacts)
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
  /\ round' = IF event' = "NextRound" \/ (state = "Generate" /\ event' = "NeedsCompact") THEN round + 1 ELSE round
  /\ compacts' = IF state = "Compact" /\ event' # "ReplyReady" THEN compacts + 1 ELSE compacts
  /\ previous' = state
  /\ badAdvance' = (outstanding # state)
  /\ badSealReply' = (state = "Seal" /\ event' = "ReplyReady" /\ stopLatched)
  /\ UNCHANGED <<releaseSeen,badLaunch>>

\* Stop after accepted publication retains settling authority. Otherwise a
\* pending effect must join before a close; no successor may be launched.
Stop ==
  /\ state \in Active /\ ~stopPending /\ ~stopLatched
  /\ (published \/ outstanding # "NONE")
  /\ IF published
       THEN /\ stopLatched' = TRUE /\ stopPending' = FALSE
       ELSE /\ stopPending' = TRUE /\ stopLatched' = FALSE
  /\ UNCHANGED <<state,event,outstanding,published,draft,calls,answer,round,
                 compacts,releaseSeen,previous,badLaunch,badSealReply,badAdvance,finalizing,finalizeSeen,badFinalizationBatch>>

\* Failure/rejected submit, interrupted pre-publication effect, completed
\* reply, or sealed stopped batch establishes the close obligation.
Finish ==
  /\ state \in Active /\ Next /\ event' = "Finish"
  /\ outstanding' = "NONE" /\ stopPending' = FALSE
  /\ previous' = state
  /\ UNCHANGED <<published,draft,stopLatched,calls,answer,round,
                 compacts,releaseSeen,badLaunch,badSealReply,badAdvance,finalizing,finalizeSeen,badFinalizationBatch>>

\* Release is the matching close receipt or recognised no-open/retained
\* cleanup obligation. It cannot manufacture a new effect.
Release ==
  /\ state = "Close" /\ outstanding \in {"NONE","Close"}
  /\ Next /\ event' = "Release"
  /\ outstanding' = "NONE" /\ releaseSeen' = TRUE /\ previous' = state
  /\ UNCHANGED <<published,draft,stopPending,stopLatched,calls,answer,
                  round,compacts,badLaunch,badSealReply,badAdvance,finalizing,finalizeSeen,badFinalizationBatch>>

SafetySpec == SafetyInit /\ [][Launch \/ Advance \/ Stop \/ Finish \/ Release]_vars

OwnerTypes ==
  /\ TypeOK
  /\ outstanding \in States \cup {"NONE"}
  /\ published \in BOOLEAN /\ draft \in BOOLEAN
  /\ stopPending \in BOOLEAN /\ stopLatched \in BOOLEAN
  /\ calls \in 0..MaxCalls /\ round \in 1..MaxRound /\ compacts \in 0..MaxCompacts
  /\ finalizing \in BOOLEAN /\ finalizeSeen \in BOOLEAN /\ badFinalizationBatch \in BOOLEAN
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
====
