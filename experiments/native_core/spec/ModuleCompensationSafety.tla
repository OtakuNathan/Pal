---- MODULE ModuleCompensationSafety ----
EXTENDS ModuleCompensationPhase, Naturals
VARIABLES previous, target, withdrawn, restored, retiring,
          priorState, priorPrevious, last
vars == <<state,event,previous,target,withdrawn,restored,retiring,priorState,priorPrevious,last>>

SafetyInit ==
  /\ Init /\ previous \in {0,2} /\ target=1
  /\ withdrawn=[n \in 1..2 |-> 0] /\ restored=0 /\ retiring=FALSE
  /\ priorState="Withdraw" /\ priorPrevious=previous /\ last="init"

WithdrawOK ==
  /\ Next /\ event'=IF previous=0 THEN "WithdrawDone" ELSE "WithdrawContinue"
  /\ withdrawn'=[withdrawn EXCEPT ![target]=@+1]
  /\ last'="withdrawok" /\ UNCHANGED <<previous,target,restored,retiring>>

WithdrawFailed ==
  /\ state="Withdraw" /\ last'="withdrawfailed"
  /\ UNCHANGED <<state,event,previous,target,withdrawn,restored,retiring>>

RestoreOK ==
  /\ Next /\ event'="RestoreDone"
  /\ restored'=restored+1 /\ last'="restoreok"
  /\ UNCHANGED <<previous,target,withdrawn,retiring>>

RestoreFailed ==
  /\ state="Restore" /\ last'="restorefailed"
  /\ UNCHANGED <<state,event,previous,target,withdrawn,restored,retiring>>

Discard ==
  /\ previous#0 /\ Next /\ event'="DiscardRestoration"
  /\ target'=IF state="Restore" THEN previous ELSE target
  /\ previous'=0 /\ retiring'=TRUE /\ last'="discard"
  /\ UNCHANGED <<withdrawn,restored>>

SafetyNext ==
  /\ (WithdrawOK \/ WithdrawFailed \/ RestoreOK \/ RestoreFailed \/ Discard)
  /\ priorState'=state /\ priorPrevious'=previous

SafetySpec == SafetyInit /\ [][SafetyNext]_vars
CompensationType ==
  /\ TypeOK /\ previous \in {0,2} /\ target \in 1..2
  /\ restored \in 0..1 /\ \A n \in 1..2: withdrawn[n] \in 0..2
DoNotRepeat == \A n \in 1..2: withdrawn[n]<=1
NoRetiredRestore == last="restoreok" => ~retiring /\ priorPrevious#0
ExactDiscard == last="discard" /\ priorState="Restore" => target=priorPrevious /\ previous=0
====
