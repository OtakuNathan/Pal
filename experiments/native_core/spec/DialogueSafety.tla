---- MODULE DialogueSafety ----
EXTENDS DialoguePhase, Naturals
\* The real model and storage lanes own physical receipts. These bounded
\* companion variables describe the consumer's one exact outstanding credit.
VARIABLES next, pending, ready, claimed, priorPending, revision, observedRevision,
          measured, stopped, stream, terminal, joined, closed, accepted, durable, last, permit, claimedPermit, priorPermit
Limit == 17
vars == <<state,event,next,pending,ready,claimed,priorPending,revision,observedRevision,
          measured,stopped,stream,terminal,joined,closed,accepted,durable,last,permit,claimedPermit,priorPermit>>
SafetyInit ==
  /\ Init /\ next=1 /\ pending=0 /\ ready=FALSE /\ claimed=0 /\ priorPending=0
  /\ revision=0 /\ observedRevision=0 /\ measured=FALSE /\ stopped=FALSE
  /\ stream=FALSE /\ terminal=FALSE /\ joined=FALSE /\ closed=FALSE /\ accepted=FALSE
  /\ durable=FALSE /\ last="init" /\ permit=0 /\ claimedPermit=0 /\ priorPermit=0
Arm ==
  /\ pending=0 /\ next<=Limit
  /\ pending'=next /\ next'=next+1 /\ ready'=FALSE
SelectWait ==
  /\ pending#0 /\ ready
  /\ \E ticket \in 1..Limit:
       /\ ticket=pending /\ claimed'=ticket
  /\ pending'=0 /\ ready'=FALSE
Claim == SelectWait /\ UNCHANGED next

Restore ==
  /\ Next /\ event'="Restore" /\ Arm /\ last'="restore"
  /\ UNCHANGED <<claimed,revision,observedRevision,measured,stopped,stream,terminal,joined,closed,accepted,durable,permit,claimedPermit>>
Complete ==
  /\ pending#0 /\ ~ready /\ ready'=TRUE /\ last'="complete"
  /\ UNCHANGED <<state,event,next,pending,claimed,revision,observedRevision,measured,stopped,stream,terminal,joined,closed,accepted,durable,permit,claimedPermit>>
TakeRestore ==
  /\ state="Restoring" /\ Claim /\ Next /\ event'="Restored" /\ last'="take"
  /\ UNCHANGED <<revision,observedRevision,measured,stopped,stream,terminal,joined,closed,accepted,durable,permit,claimedPermit>>
Control ==
  /\ Next /\ event'="Control" /\ Arm /\ last'="control"
  /\ UNCHANGED <<claimed,revision,observedRevision,measured,stopped,stream,terminal,joined,closed,accepted,durable,permit,claimedPermit>>
TakeControl ==
  /\ state="Controlling" /\ Claim /\ Next /\ event'="Finish" /\ last'="take"
  /\ UNCHANGED <<revision,observedRevision,measured,stopped,stream,terminal,joined,closed,accepted,durable,permit,claimedPermit>>
Begin ==
  /\ Next /\ event'="Begin" /\ pending=0 /\ permit=0
  /\ revision'=0 /\ observedRevision'=0 /\ measured'=FALSE /\ stopped'=FALSE
  /\ stream'=FALSE /\ terminal'=FALSE /\ joined'=FALSE /\ closed'=FALSE /\ accepted'=FALSE /\ durable'=FALSE
  /\ last'="begin" /\ UNCHANGED <<next,pending,ready,claimed,permit,claimedPermit>>
SelectPermit ==
  /\ permit#0 /\ pending=0
  /\ \E ticket \in 1..Limit:
       /\ ticket=permit /\ claimedPermit'=ticket
ClaimPermit == SelectPermit /\ permit'=0
OpenRecord ==
  /\ state="OpeningRecord" /\ pending=0 /\ permit=0 /\ next<=Limit
  /\ Next /\ event'="RecordOpened" /\ last'="record-opened"
  /\ permit'=next /\ next'=next+1
  /\ UNCHANGED <<pending,ready,claimed,revision,observedRevision,measured,stopped,stream,terminal,joined,closed,accepted,durable,claimedPermit>>
SaveOpening ==
  /\ state="OpenedRecord" /\ next<Limit
  /\ ClaimPermit /\ Next /\ event'="SaveOpening" /\ Arm /\ last'="save-opening"
  /\ UNCHANGED <<claimed,revision,observedRevision,measured,stopped,stream,terminal,joined,closed,accepted,durable>>
RefuseOpening ==
  /\ state="OpenedRecord" /\ next<Limit
  /\ SelectPermit /\ Next /\ event'="OpeningSaveRefused"
  /\ permit'=next /\ next'=next+1 /\ last'="refuse-opening"
  /\ UNCHANGED <<pending,ready,claimed,revision,observedRevision,measured,stopped,stream,terminal,joined,closed,accepted,durable>>
TakeOpening ==
  /\ state="SavingOpening" /\ next<=Limit
  /\ SelectWait /\ Next /\ event'="OpeningSaveJoined"
  /\ permit'=next /\ next'=next+1 /\ last'="take-opening"
  /\ UNCHANGED <<revision,observedRevision,measured,stopped,stream,terminal,joined,closed,accepted,durable,claimedPermit>>
Preflight ==
  /\ state \in {"OpenedRecord","OpeningSettled"} /\ ~stopped
  /\ ClaimPermit /\ Next /\ event'="PrepareRecord" /\ last'="preflight"
  /\ UNCHANGED <<next,pending,ready,claimed,revision,observedRevision,measured,stopped,stream,terminal,joined,closed,accepted,durable>>
CancelOpening ==
  /\ state \in {"OpenedRecord","OpeningSettled"} /\ stopped
  /\ ClaimPermit /\ last'="cancel-opening"
  /\ UNCHANGED <<state,event,next,pending,ready,claimed,revision,observedRevision,measured,stopped,stream,terminal,joined,closed,accepted,durable>>
Measure ==
  /\ state="Preparing" /\ (~measured \/ observedRevision#revision) /\ ~closed /\ permit=0
  /\ Next /\ event'="Measure" /\ Arm /\ observedRevision'=revision /\ measured'=FALSE /\ last'="measure"
  /\ UNCHANGED <<claimed,revision,stopped,stream,terminal,joined,closed,accepted,durable,permit,claimedPermit>>
TakeMeasure ==
  /\ state="Preparing" /\ Claim /\ measured'=TRUE /\ last'="take"
  /\ UNCHANGED <<state,event,revision,observedRevision,stopped,stream,terminal,joined,closed,accepted,durable,permit,claimedPermit>>
Clarify ==
  /\ ((state="Preparing" /\ pending#0) \/ (state \in {"OpenedRecord","OpeningSettled","Prepared"} /\ permit#0)) /\ revision<1 /\ ~stopped
  /\ revision'=revision+1 /\ last'="clarify"
  /\ UNCHANGED <<state,event,next,pending,ready,claimed,observedRevision,measured,stopped,stream,terminal,joined,closed,accepted,durable,permit,claimedPermit>>
Stop ==
  /\ ((state \in {"SavingOpening","Preparing","Opening","Observing","Joining"} /\ pending#0) \/ (state \in {"OpenedRecord","OpeningSettled","Prepared","Draft"} /\ permit#0))
  /\ stopped'=TRUE /\ last'="stop"
  /\ UNCHANGED <<state,event,next,pending,ready,claimed,revision,observedRevision,measured,stream,terminal,joined,closed,accepted,durable,permit,claimedPermit>>
\* A joined read-only preparation issues a separate, one-use receipt.
PreparePermit ==
  /\ state="Preparing" /\ pending=0 /\ ~closed /\ measured /\ permit=0 /\ next<=Limit
  /\ ~stopped /\ observedRevision=revision
  /\ Next /\ event'="Prepared" /\ last'="prepared"
  /\ permit'=next /\ next'=next+1
  /\ UNCHANGED <<pending,ready,claimed,revision,observedRevision,measured,stopped,stream,terminal,joined,closed,accepted,durable,claimedPermit>>
Remeasure ==
  /\ state="Prepared" /\ ~closed /\ ~stopped /\ observedRevision#revision
  /\ ClaimPermit /\ Next /\ event'="Measure" /\ Arm
  /\ observedRevision'=revision /\ measured'=FALSE /\ last'="remeasure"
  /\ UNCHANGED <<claimed,revision,stopped,stream,terminal,joined,closed,accepted,durable>>
CancelPrepared ==
  /\ state="Prepared" /\ stopped
  /\ ClaimPermit /\ last'="cancel-prepared"
  /\ UNCHANGED <<state,event,next,pending,ready,claimed,revision,observedRevision,measured,stopped,stream,terminal,joined,closed,accepted,durable>>
Open ==
  /\ state="Prepared" /\ measured /\ ~closed
  /\ observedRevision=revision /\ ~stopped
  /\ ClaimPermit /\ Next /\ event'="Open" /\ Arm /\ last'="open"
  /\ UNCHANGED <<claimed,revision,observedRevision,measured,stopped,stream,terminal,joined,closed,accepted,durable>>
TakeOpen ==
  /\ state="Opening" /\ Claim /\ stream' \in BOOLEAN /\ last'="take"
  /\ UNCHANGED <<state,event,revision,observedRevision,measured,stopped,terminal,joined,closed,accepted,durable,permit,claimedPermit>>
Observe ==
  /\ stream /\ ~terminal /\ Next /\ event'="Observe" /\ Arm /\ last'="observe"
  /\ UNCHANGED <<claimed,revision,observedRevision,measured,stopped,stream,terminal,joined,closed,accepted,durable,permit,claimedPermit>>
TakeObserve ==
  /\ state="Observing" /\ Claim /\ terminal' \in BOOLEAN /\ last'="take"
  /\ UNCHANGED <<state,event,revision,observedRevision,measured,stopped,stream,joined,closed,accepted,durable,permit,claimedPermit>>
Join ==
  /\ stream /\ Next /\ event'="Join" /\ Arm /\ last'="join"
  /\ UNCHANGED <<claimed,revision,observedRevision,measured,stopped,stream,terminal,joined,closed,accepted,durable,permit,claimedPermit>>
TakeJoin ==
  /\ state="Joining" /\ Claim /\ stream'=FALSE /\ joined'=TRUE /\ last'="take"
  /\ UNCHANGED <<state,event,revision,observedRevision,measured,stopped,terminal,closed,accepted,durable,permit,claimedPermit>>

\* Model join supplies a private draft receipt. Acceptance publishes
\* only that exact draft; record closure and durable save are separate.
DraftPermit ==
  /\ state="Joining" /\ pending=0 /\ permit=0 /\ ~stream /\ ~closed /\ next<=Limit
  /\ joined /\ terminal /\ ~stopped
  /\ Next /\ event'="DraftReady" /\ last'="draft"
  /\ permit'=next /\ next'=next+1
  /\ UNCHANGED <<pending,ready,claimed,revision,observedRevision,measured,stopped,stream,terminal,joined,closed,accepted,durable,claimedPermit>>
AcceptDraft ==
  /\ state="Draft" /\ ~stopped /\ next<=Limit
  /\ SelectPermit /\ Next /\ event'="AcceptDraft"
  /\ accepted'=TRUE /\ permit'=next /\ next'=next+1 /\ last'="accept"
  /\ UNCHANGED <<pending,ready,claimed,revision,observedRevision,measured,stopped,stream,terminal,joined,closed,durable>>
DiscardDraft ==
  /\ state="Draft" /\ stopped /\ next<=Limit
  /\ SelectPermit /\ Next /\ event'="CloseRecord"
  /\ accepted'=FALSE /\ permit'=next /\ next'=next+1 /\ last'="discard-draft"
  /\ UNCHANGED <<pending,ready,claimed,revision,observedRevision,measured,stopped,stream,terminal,joined,closed,durable>>
RequestClose ==
  /\ state \in {"OpeningRecord","OpenedRecord","OpeningSettled","Preparing","Prepared","Opening","Joining"} /\ pending=0 /\ permit=0 /\ ~stream /\ ~closed /\ next<=Limit
  /\ Next /\ event'="CloseRecord" /\ accepted'=FALSE
  /\ permit'=next /\ next'=next+1 /\ last'="close-ready"
  /\ UNCHANGED <<pending,ready,claimed,revision,observedRevision,measured,stopped,stream,terminal,joined,closed,durable,claimedPermit>>
SaveRound ==
  /\ state="ClosingRecord" /\ accepted /\ ~closed /\ next<Limit
  /\ ClaimPermit /\ Next /\ event'="SaveRound" /\ Arm /\ last'="save-round"
  /\ UNCHANGED <<claimed,revision,observedRevision,measured,stopped,stream,terminal,joined,closed,accepted,durable>>
RefuseRound ==
  /\ state="ClosingRecord" /\ accepted /\ ~closed /\ next<Limit
  /\ SelectPermit /\ Next /\ event'="RoundSaveRefused"
  /\ permit'=next /\ next'=next+1 /\ last'="refuse-round"
  /\ UNCHANGED <<pending,ready,claimed,revision,observedRevision,measured,stopped,stream,terminal,joined,closed,accepted,durable>>
TakeRound ==
  /\ state="SealingRound" /\ next<=Limit
  /\ SelectWait /\ Next /\ event'="RoundSaveJoined"
  /\ permit'=next /\ next'=next+1 /\ last'="take-round"
  /\ UNCHANGED <<revision,observedRevision,measured,stopped,stream,terminal,joined,closed,accepted,durable,claimedPermit>>
CloseRecord ==
  /\ state \in {"ClosingRecord","RoundSettled"} /\ ~closed /\ ~stream
  /\ ClaimPermit /\ closed'=TRUE /\ last'="close-record"
  /\ UNCHANGED <<state,event,next,pending,ready,claimed,revision,observedRevision,measured,stopped,stream,terminal,joined,accepted,durable>>
Save ==
  /\ closed /\ pending=0 /\ ~stream /\ Next /\ event'="Save" /\ Arm /\ last'="save"
  /\ UNCHANGED <<claimed,revision,observedRevision,measured,stopped,stream,terminal,joined,closed,accepted,durable,permit,claimedPermit>>
TakeSave ==
  /\ state="Saving" /\ Claim /\ Next /\ event' \in {"Finish","Fault"}
  /\ durable'=(event'="Finish") /\ last'="take"
  /\ UNCHANGED <<revision,observedRevision,measured,stopped,stream,terminal,joined,closed,accepted,permit,claimedPermit>>
Close ==
  /\ pending=0 /\ permit=0 /\ ~stream /\ Next /\ event'="Close" /\ last'="close"
  /\ UNCHANGED <<next,pending,ready,claimed,revision,observedRevision,measured,stopped,stream,terminal,joined,closed,accepted,durable,permit,claimedPermit>>
SafetyNext ==
  /\ (Restore \/ Complete \/ TakeRestore \/ Control \/ TakeControl \/ Begin \/ OpenRecord \/ SaveOpening \/ RefuseOpening \/ TakeOpening \/ Preflight \/ CancelOpening \/ Measure \/ TakeMeasure \/ Clarify \/ Stop \/ PreparePermit \/ Remeasure \/ CancelPrepared \/ Open \/ TakeOpen
       \/ Observe \/ TakeObserve \/ Join \/ TakeJoin \/ DraftPermit \/ AcceptDraft \/ DiscardDraft \/ RequestClose \/ SaveRound \/ RefuseRound \/ TakeRound \/ CloseRecord \/ Save \/ TakeSave \/ Close)
  /\ priorPending'=pending /\ priorPermit'=permit
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
ExactJoin == last \in {"take","take-opening","take-round"} => claimed=priorPending /\ priorPending#0
ExactPermit == last \in {"save-opening","refuse-opening","preflight","cancel-opening","open","remeasure","cancel-prepared","accept","discard-draft","save-round","refuse-round","close-record"} => claimedPermit=priorPermit /\ priorPermit#0
NoStalePreparation == last="open" => observedRevision=revision
NoPreflightAfterStop == last="preflight" => ~stopped
NoOpenAfterStop == last="open" => ~stopped
DraftAfterJoin == state="Draft" => joined /\ terminal /\ ~stream
AcceptedAfterJoin == accepted => joined /\ terminal /\ ~stopped /\ ~stream
RoundAfterAcceptance == state \in {"SealingRound","RoundSettled"} => accepted
SaveAfterClose == state="Saving" \/ durable => closed
SingleCredit == (permit#0 => state \in {"OpenedRecord","OpeningSettled","Prepared","Draft","ClosingRecord","RoundSettled"} /\ pending=0 /\ ~stream) /\ (ready => pending#0) /\ (state \in {"Ready","Closed"} => pending=0 /\ ~stream)
====
