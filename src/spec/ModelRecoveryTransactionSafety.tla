---- MODULE ModelRecoveryTransactionSafety ----
EXTENDS ModelRecoveryTransactionPhase, Naturals
VARIABLES enabled, allowEscalation, firstCommit, currentCommit, currentLength,
          continuations, sends, escalated, discarded, retained, ticket, lastReceipt
vars == <<state,event,enabled,allowEscalation,firstCommit,currentCommit,currentLength,
          continuations,sends,escalated,discarded,retained,ticket,lastReceipt>>
Limit == 2
SafetyInit == Init /\ enabled \in BOOLEAN /\ allowEscalation \in BOOLEAN
              /\ firstCommit \in BOOLEAN /\ currentCommit=firstCommit /\ currentLength=TRUE
              /\ continuations=0 /\ sends=0 /\ escalated=FALSE /\ discarded=0 /\ retained=0
              /\ ticket=1 /\ lastReceipt=0
Exact == \E receipt \in 0..ticket:
           /\ receipt=ticket /\ lastReceipt'=receipt /\ ticket'=ticket+1
Inspect == /\ Next
           /\ IF firstCommit THEN event'="KeepOriginal"
               ELSE IF ~enabled THEN event'="Disabled"
               ELSE IF allowEscalation THEN event'="OfferEscalation"
               ELSE event'="KeepFragment"
           /\ Exact
           /\ UNCHANGED <<enabled,allowEscalation,firstCommit,currentCommit,currentLength,
                          continuations,sends,escalated,discarded,retained>>
AdmitEscalation == /\ Next /\ event'="AdmitEscalation"
                   /\ ~firstCommit /\ enabled /\ ~escalated
                   /\ Exact /\ sends'=sends+1 /\ escalated'=TRUE /\ discarded'=1
                   /\ UNCHANGED <<enabled,allowEscalation,firstCommit,currentCommit,currentLength,continuations,retained>>
RefuseEscalation == /\ Next /\ event'="RefuseEscalation" /\ Exact
                    /\ UNCHANGED <<enabled,allowEscalation,firstCommit,currentCommit,currentLength,
                                   continuations,sends,escalated,discarded,retained>>
Sanitize == /\ Next /\ event' \in {"OfferContinuation","Exhausted","SanitizedOnly"}
            /\ currentLength /\ ~currentCommit
            /\ IF state="SanitizingOnly" THEN event'="SanitizedOnly" /\ retained'=retained
               ELSE /\ (IF continuations<Limit THEN event'="OfferContinuation" ELSE event'="Exhausted")
                    /\ retained'=retained+1
            /\ Exact
            /\ UNCHANGED <<enabled,allowEscalation,firstCommit,currentCommit,currentLength,
                           continuations,sends,escalated,discarded>>
AdmitContinuation == /\ Next /\ event'="AdmitContinuation" /\ continuations<Limit
                     /\ Exact /\ continuations'=continuations+1 /\ sends'=sends+1
                     /\ UNCHANGED <<enabled,allowEscalation,firstCommit,currentCommit,currentLength,
                                    escalated,discarded,retained>>
RefuseContinuation == /\ Next /\ event'="RefuseContinuation" /\ Exact
                      /\ UNCHANGED <<enabled,allowEscalation,firstCommit,currentCommit,currentLength,
                                     continuations,sends,escalated,discarded,retained>>
Response == /\ Next /\ event' \in {"Truncated","Final"}
            /\ currentCommit' \in BOOLEAN /\ currentLength' \in BOOLEAN
            /\ IF ~currentCommit' /\ currentLength' THEN event'="Truncated" /\ retained'=retained
               ELSE event'="Final" /\ retained'=retained+1
            /\ Exact
            /\ UNCHANGED <<enabled,allowEscalation,firstCommit,continuations,sends,escalated,discarded>>
Merged == /\ Next /\ event'="Merged" /\ retained>0 /\ Exact
          /\ discarded'=0 /\ retained'=0
          /\ UNCHANGED <<enabled,allowEscalation,firstCommit,currentCommit,currentLength,continuations,sends,escalated>>
Abort == /\ Next /\ event'="Abort" /\ Exact
         /\ discarded'=0 /\ retained'=0
         /\ UNCHANGED <<enabled,allowEscalation,firstCommit,currentCommit,currentLength,continuations,sends,escalated>>
SafetyNext == Inspect \/ AdmitEscalation \/ RefuseEscalation \/ Sanitize \/ AdmitContinuation \/ RefuseContinuation \/ Response \/ Merged \/ Abort
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
NoCommittedRegeneration == firstCommit => sends=0 /\ continuations=0 /\ ~escalated
NoDisabledSend == ~enabled => sends=0
BoundedSends == continuations<=Limit /\ sends=continuations+(IF escalated THEN 1 ELSE 0)
BoundedOffer == state="ProbingContinuation" => continuations<Limit
DiscardOnlyEscalation == discarded<=1 /\ (discarded=1 => escalated)
MergeHasFragment == state="Merging" => retained>0
ExactReceipt == lastReceipt+1=ticket
CommitNotSanitized == state \in {"SanitizingOnly","Sanitizing","ProbingContinuation","AwaitingContinuation"} => ~currentCommit
====
