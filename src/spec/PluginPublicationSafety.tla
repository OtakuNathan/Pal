---- MODULE PluginPublicationSafety ----
EXTENDS PluginPublicationPhase, Naturals, Sequences
\* An exact staged attach, including rollback receipt and generation custody.
VARIABLES seq, receipt, facts, closed, priorSeq, priorState, last
vars == <<state,event,seq,receipt,facts,closed,priorSeq,priorState,last>>
Stages == <<"Load","CreateScope","StartPlugin","Register","Claim","InstallChannel","InstallExecution","MarkPublish",
            "ProviderRefs","PromptFragments","EventSources","EventHandlers","ModuleCapabilities","ControlHandlers",
            "DeferControl","BindGeneration","BindHandles","PublishModule","Observer","Subscriptions","SetAttached","Commit">>
Main == {Stages[i] : i \in 1..Len(Stages)}
Recovery == {"Rollback","RetainRollback","RetainGeneration","ReleaseGeneration","PublishFailure"}
SafetyInit ==
  /\ Init /\ seq=0 /\ receipt=0 /\ closed=FALSE
  /\ facts=[visited |-> <<>>, bound |-> FALSE, failed |-> FALSE, conflict |-> FALSE,
             rollback |-> FALSE, debt |-> FALSE, exact |-> FALSE, retained |-> FALSE,
             released |-> FALSE, recorded |-> FALSE, committed |-> FALSE, propagated |-> FALSE]
  /\ priorSeq=0 /\ priorState=state /\ last="init"
Start ==
  /\ state="Start" /\ Next /\ seq'=1 /\ last'="start"
  /\ facts'=[facts EXCEPT !.conflict=(state'="PublishFailure")]
  /\ UNCHANGED <<receipt,closed>>
MainSuccess ==
  /\ state \in Main /\ Next /\ event'# "Rollback"
  /\ facts'=[facts EXCEPT !.visited=Append(@,state),
                         !.bound=IF state="BindGeneration" THEN TRUE ELSE @,
                         !.committed=(state="Commit")]
MainFailure ==
  /\ state \in Main /\ Next /\ event'="Rollback"
  /\ facts'=[facts EXCEPT !.failed=TRUE]
Rollback ==
  /\ state="Rollback" /\ Next
  /\ \E debt \in BOOLEAN, exact \in BOOLEAN:
     /\ exact => facts.bound
     /\ event'=CASE debt /\ ~facts.bound -> "RetainRollback"
                     [] debt /\ exact -> "RetainGeneration"
                     [] ~debt /\ exact -> "ReleaseGeneration"
                     [] OTHER -> "PublishFailure"
     /\ facts'=[facts EXCEPT !.rollback=TRUE, !.debt=debt, !.exact=exact]
Retain ==
  /\ state \in {"RetainRollback","RetainGeneration"} /\ Next /\ event'="PublishFailure"
  /\ facts'=[facts EXCEPT !.retained=TRUE]
Release ==
  /\ state="ReleaseGeneration" /\ Next /\ event'="PublishFailure"
  /\ facts'=[facts EXCEPT !.released=TRUE]
PublishFailed ==
  /\ state="PublishFailure" /\ Next /\ event'="Finish"
  /\ facts'=[facts EXCEPT !.recorded=TRUE]
RecoveryFailure ==
  /\ state \in Recovery /\ Next /\ event'="Finish"
  /\ facts'=[facts EXCEPT !.propagated=TRUE]
Settle ==
  /\ ~closed /\ state \notin {"Start","Done"}
  /\ receipt' \in 0..30 /\ receipt'=seq
  /\ (MainSuccess \/ MainFailure \/ Rollback \/ Retain \/ Release \/ PublishFailed \/ RecoveryFailure)
  /\ seq'=seq+1 /\ last'="settle" /\ UNCHANGED closed
Refuse ==
  /\ state \notin {"Start","Done"} /\ receipt' \in 0..30 /\ receipt'#seq
  /\ last'="refuse" /\ UNCHANGED <<state,event,seq,facts,closed>>
Close ==
  /\ ~closed /\ state="Done" /\ closed'=TRUE /\ last'="close"
  /\ UNCHANGED <<state,event,seq,receipt,facts>>
SafetyNext ==
  /\ (Start \/ Settle \/ Refuse \/ Close)
  /\ priorSeq'=seq /\ priorState'=state
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
ExactReceipt == last="settle" => receipt=priorSeq /\ seq=priorSeq+1
RefusalPreserves == last="refuse" => state=priorState /\ seq=priorSeq
Ordered == facts.visited = SubSeq(Stages,1,Len(facts.visited))
BindBeforePublish == Len(facts.visited)>=17 => facts.bound
CommitAfterBind == facts.committed => facts.bound /\ facts.visited=Stages /\ state="Done"
NoFailedCommit == facts.failed => ~facts.committed
RollbackBeforeRecord == facts.recorded => facts.conflict \/ (facts.failed /\ facts.rollback)
ExactRelease == facts.released => facts.bound /\ facts.exact /\ facts.rollback /\ ~facts.debt
RetainDebt == facts.retained => facts.rollback /\ facts.debt /\ (~facts.bound \/ facts.exact)
DebtBeforeRecord == facts.recorded /\ facts.debt /\ (~facts.bound \/ facts.exact) => facts.retained
ReleaseBeforeRecord == facts.recorded /\ facts.exact /\ ~facts.debt => facts.released
PropagatedStops == facts.propagated => state="Done" /\ ~facts.committed
TerminalBeforeClose == closed => state="Done"
====
