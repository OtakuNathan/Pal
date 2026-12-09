---- MODULE PluginRetirementSafety ----
EXTENDS PluginRetirementPhase, Naturals
\* One exact member (fresh generation, retiring generation, rollback
\* debt, or vacant record). Physical results are bounded observations.
VARIABLES mode, seq, receipt, preflightOK, withdrawn, committed, resumed, cleanupOK, cleanupFailed,
          retained, released, success, closed, priorState, priorSeq, priorClosed, last
vars == <<state,event,mode,seq,receipt,preflightOK,withdrawn,committed,resumed,cleanupOK,cleanupFailed,
          retained,released,success,closed,priorState,priorSeq,priorClosed,last>>
SafetyInit ==
  /\ Init /\ mode \in {"fresh","retry","rollback","vacant"}
  /\ seq=0 /\ receipt=0 /\ preflightOK=FALSE /\ withdrawn=FALSE /\ committed=(mode="retry")
  /\ resumed=FALSE /\ cleanupOK=FALSE /\ cleanupFailed=FALSE /\ retained=FALSE
  /\ released=FALSE /\ success=FALSE /\ closed=FALSE
  /\ priorState=state /\ priorSeq=0 /\ priorClosed=FALSE /\ last="init"
Start ==
  /\ state="Start" /\ Next
  /\ event'=CASE mode="fresh" -> "Check" [] mode="vacant" -> "MarkDetached" [] OTHER -> "Cleanup"
  /\ seq'=1 /\ last'="start"
  /\ UNCHANGED <<receipt,preflightOK,withdrawn,committed,resumed,cleanupOK,cleanupFailed,retained,released,success,closed>>
Preflight ==
  /\ state="Preflight"
  /\ ( ( /\ Next /\ event'="Withdraw" /\ preflightOK'=TRUE )
       \/ ( /\ Next /\ event'="Resume" /\ UNCHANGED preflightOK ) )
  /\ UNCHANGED <<withdrawn,committed,resumed,cleanupOK,cleanupFailed,retained,released,success>>
Withdraw ==
  /\ state="Withdraw"
  /\ ( ( /\ Next /\ event'="Commit" /\ withdrawn'=TRUE )
       \/ ( /\ Next /\ event'="Resume" /\ UNCHANGED withdrawn ) )
  /\ UNCHANGED <<preflightOK,committed,resumed,cleanupOK,cleanupFailed,retained,released,success>>
Resume ==
  /\ state="Resume"
  /\ ( ( /\ Next /\ event'="AttachedError" /\ resumed'=TRUE )
       \/ ( /\ Next /\ event'="Finish" /\ UNCHANGED resumed ) )
  /\ UNCHANGED <<preflightOK,withdrawn,committed,cleanupOK,cleanupFailed,retained,released,success>>
Commit ==
  /\ state="Commit"
  /\ ( ( /\ Next /\ event'="MarkDetached" /\ committed'=TRUE )
       \/ ( /\ Next /\ event'="Finish" /\ UNCHANGED committed ) )
  /\ UNCHANGED <<preflightOK,withdrawn,resumed,cleanupOK,cleanupFailed,retained,released,success>>
Mark ==
  /\ state="MarkDetached"
  /\ ( ( /\ Next /\ event'="Finish" /\ UNCHANGED success )
       \/ ( /\ mode="vacant" /\ Next /\ event'="Finish" /\ success'=TRUE )
       \/ ( /\ mode#"vacant" /\ Next /\ event'="Cleanup" /\ UNCHANGED success ) )
  /\ UNCHANGED <<preflightOK,withdrawn,committed,resumed,cleanupOK,cleanupFailed,retained,released>>
Cleanup ==
  /\ state="Cleanup"
  /\ ( ( /\ Next /\ event'="Finalize" /\ cleanupOK'=TRUE /\ UNCHANGED cleanupFailed )
       \/ ( /\ Next /\ event'=(IF mode="rollback" THEN "CleanupFailed" ELSE "Retain")
             /\ cleanupFailed'=TRUE /\ UNCHANGED cleanupOK )
       \/ ( /\ Next /\ event'="Finish" /\ UNCHANGED <<cleanupOK,cleanupFailed>> ) )
  /\ UNCHANGED <<preflightOK,withdrawn,committed,resumed,retained,released,success>>
Retain ==
  /\ state="RetainFailure"
  /\ ( ( /\ Next /\ event'="CleanupFailed" /\ retained'=TRUE )
       \/ ( /\ Next /\ event'="Finish" /\ UNCHANGED retained ) )
  /\ UNCHANGED <<preflightOK,withdrawn,committed,resumed,cleanupOK,cleanupFailed,released,success>>
Finalize ==
  /\ state="Finalize"
  /\ ( ( /\ Next /\ event'="Finish" /\ released'=TRUE /\ success'=TRUE )
       \/ ( /\ Next /\ event'=(IF mode="fresh" THEN "CleanupFailed" ELSE "Finish")
             /\ UNCHANGED <<released,success>> ) )
  /\ UNCHANGED <<preflightOK,withdrawn,committed,resumed,cleanupOK,cleanupFailed,retained>>
Publish ==
  /\ state \in {"PublishAttachedError","PublishCleanupFailed"} /\ Next /\ event'="Finish"
  /\ UNCHANGED <<preflightOK,withdrawn,committed,resumed,cleanupOK,cleanupFailed,retained,released,success>>
Settle ==
  /\ ~closed /\ state \notin {"Start","Done"}
  /\ receipt' \in 0..11 /\ receipt'=seq
  /\ (Preflight \/ Withdraw \/ Resume \/ Commit \/ Mark \/ Cleanup \/ Retain \/ Finalize \/ Publish)
  /\ seq'=seq+1 /\ last'="settle" /\ UNCHANGED closed
Refuse ==
  /\ state \notin {"Start","Done"} /\ receipt' \in 0..11 /\ receipt'#seq
  /\ last'="refuse"
  /\ UNCHANGED <<state,event,seq,preflightOK,withdrawn,committed,resumed,cleanupOK,cleanupFailed,retained,released,success,closed>>
Close ==
  /\ ~closed /\ state="Done" /\ closed'=TRUE /\ last'="close"
  /\ UNCHANGED <<state,event,seq,receipt,preflightOK,withdrawn,committed,resumed,cleanupOK,cleanupFailed,retained,released,success>>
SafetyNext ==
  /\ (Start \/ Settle \/ Refuse \/ Close) /\ UNCHANGED mode
  /\ priorState'=state /\ priorSeq'=seq /\ priorClosed'=closed
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
ExactReceipt == last="settle" => receipt=priorSeq /\ seq=priorSeq+1
RefusalPreserves == last="refuse" => state=priorState /\ seq=priorSeq
PreflightBeforeWithdrawal == withdrawn => preflightOK
WithdrawBeforeCommit == mode="fresh" /\ committed => withdrawn
CommitBeforeCleanup == mode="fresh" /\ state \in {"Cleanup","RetainFailure","Finalize"} => committed
NoResumeAfterCommit == resumed => ~committed
RetainOnCleanupFailure == mode \in {"fresh","retry"} /\ cleanupFailed /\ state="PublishCleanupFailed" => retained
ReleaseAfterCleanup == released => cleanupOK /\ ~cleanupFailed
NoFalseSuccess == success /\ mode#"vacant" => released /\ ~cleanupFailed
KnownTerminalBeforeClose == closed => state="Done"
NoLateCallback == priorClosed => closed /\ state=priorState /\ seq=priorSeq
====
