---- MODULE CompactProposalPublicationSafety ----
EXTENDS DialoguePhase, Naturals

\* Abstract owner receipts on the generated dialogue topology. Proposal
\* storage is separate from semantic publication; this model does not
\* assert filesystem behavior or arbitrary payload validity.
VARIABLES candidate, committed, routed, pending, tries, saved, retained, resumed, retryIdentity, semanticContains, last
vars == <<state,event,candidate,committed,routed,pending,tries,saved,retained,resumed,retryIdentity,semanticContains,last>>
ProposalInit ==
  /\ Init /\ candidate=FALSE /\ committed=FALSE /\ routed \in BOOLEAN
  /\ pending=FALSE /\ tries=0 /\ saved=FALSE /\ retained=FALSE /\ resumed=FALSE
  /\ retryIdentity=0 /\ semanticContains=FALSE /\ last="init"
Progress ==
  /\ ~committed /\ Next
  /\ event' \in {"Restore","Restored","Begin","RecordOpened","SaveOpening","OpeningSaveJoined","PrepareRecord",
       "BudgetCompact","BindCompact","MeasureCompact","OpenCompact","ObserveCompact","JoinCompact","ArchiveCompact","SaveCompact","ReconcileCompact"}
  /\ IF event'="JoinCompact" THEN candidate' \in BOOLEAN ELSE candidate'=candidate
  /\ last'="progress"
  /\ UNCHANGED <<committed,routed,pending,tries,saved,retained,resumed,retryIdentity,semanticContains>>
CompleteCompact ==
  /\ state="CompactReconciling" /\ Next /\ event' \in {"Finish","ResumeActive"}
  /\ committed'=TRUE /\ semanticContains'=FALSE /\ last'="compact"
  /\ UNCHANGED <<candidate,routed,pending,tries,saved,retained,resumed,retryIdentity>>
Stage ==
  /\ candidate /\ committed /\ routed /\ tries=0 /\ ~pending
  /\ pending'=TRUE /\ tries'=1 /\ last'="stage"
  /\ UNCHANGED <<state,event,candidate,committed,routed,saved,retained,resumed,retryIdentity,semanticContains>>
RefuseRoute ==
  /\ candidate /\ committed /\ ~routed /\ tries=0
  /\ tries'=1 /\ retained'=TRUE /\ last'="refuse"
  /\ UNCHANGED <<state,event,candidate,committed,routed,pending,saved,resumed,retryIdentity,semanticContains>>
Receipt ==
  /\ pending /\ pending'=FALSE /\ saved' \in BOOLEAN
  /\ retained'=(~saved' /\ tries=1) /\ last'="receipt"
  /\ UNCHANGED <<state,event,candidate,committed,routed,tries,resumed,retryIdentity,semanticContains>>
Resume ==
  /\ committed /\ ~resumed /\ (~candidate \/ (tries>0 /\ ~pending))
  /\ resumed'=TRUE /\ last'="resume"
  /\ UNCHANGED <<state,event,candidate,committed,routed,pending,tries,saved,retained,retryIdentity,semanticContains>>
Retry ==
  /\ resumed /\ retained /\ routed /\ ~saved /\ tries=1 /\ ~pending
  /\ retryIdentity' \in {1,2} /\ retryIdentity'=1
  /\ pending'=TRUE /\ tries'=2 /\ retained'=FALSE /\ last'="retry"
  /\ UNCHANGED <<state,event,candidate,committed,routed,saved,resumed,semanticContains>>
ProposalNext == Progress \/ CompleteCompact \/ Stage \/ RefuseRoute \/ Receipt \/ Resume \/ Retry
ProposalSpec == ProposalInit /\ [][ProposalNext]_vars
StageAfterCompact == tries>0 => committed /\ candidate
ExactStageRoute == last="stage" => routed
ResumeAfterStageReceipt == last="resume" /\ candidate => tries>0 /\ ~pending
RetainFailedDraft == resumed /\ candidate /\ ~saved /\ tries=1 /\ ~pending => retained
RetryExact == last="retry" => retryIdentity=1
SemanticPartition == ~semanticContains
====
