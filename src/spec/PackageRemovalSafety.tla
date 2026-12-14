---- MODULE PackageRemovalSafety ----
EXTENDS PackageRemovalPhase
VARIABLES reserved, recorded, irreversible, detached, retired, forgotten,
          confirmed, failed, recovery, previous, receipt, accepted
facts == <<state,event,reserved,recorded,irreversible,detached,retired,
           forgotten,confirmed,failed,recovery>>
vars == <<facts,previous,receipt,accepted>>
SafetyInit ==
  /\ Init /\ reserved=FALSE /\ recorded=FALSE /\ irreversible=FALSE
  /\ detached=FALSE /\ retired=FALSE /\ forgotten=FALSE
  /\ confirmed=FALSE /\ failed=FALSE /\ recovery=FALSE
  /\ previous=facts /\ receipt="current" /\ accepted=FALSE
Valid ==
  /\ Next
  /\ reserved'=(reserved \/ (state="Reserve" /\ event'="Ok"))
  /\ recorded'=(recorded \/ (state="Intent" /\ event'="Ok"))
  /\ irreversible'=(irreversible \/ (state="Detach" /\ event' # "Fail"))
  /\ detached'=(detached \/ (state="Detach" /\ event'="Ok"))
  /\ retired'=(retired \/ (state="Retire" /\ event'="Ok"))
  /\ forgotten'=(forgotten \/ (state="Forget" /\ event'="Ok"))
  /\ confirmed'=(state="Finalize" /\ event'="Ok")
  /\ failed'=(failed \/ event' # "Ok")
  /\ recovery'=(state="Recover")
SafetyNext ==
  /\ previous'=facts /\ receipt' \in {"current","stale"}
  /\ ( \/ /\ accepted'=TRUE /\ receipt'="current" /\ Valid
       \/ /\ accepted'=FALSE /\ UNCHANGED facts )
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
ExactReceipt == accepted => receipt="current"
RefusalPreserves == ~accepted => previous=facts
ReserveFirst == state="Intent" => reserved
IntentFirst == state="Detach" => recorded /\ reserved
DetachFirst == state="Retire" => detached /\ recorded
RetireFirst == state="Forget" => retired
ForgetFirst == state="Finalize" => forgotten
UndoSafe == state="Undo" => ~irreversible
RecoveryOnly == state="Recover" => irreversible /\ failed
RecoveryRequired == state="Done" /\ irreversible /\ failed => recovery
Confirmed == confirmed => state="Done" /\ forgotten /\ ~failed
Terminal == state="Done" => failed \/ confirmed
====
