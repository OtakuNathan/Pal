---- MODULE PluginScopeRollbackSafety ----
EXTENDS PluginScopeRollbackPhase, Naturals
\* One exact scope withdrawal, with bounded physical effect receipts.
VARIABLES hasScope, candidate, needsWithdrawal, seq, receipt, begun, revoked, unmounted, surface, unregistered,
          marked, stackClosed, importsDropped, registrationClosed, success, failed, closed, priorState, priorSeq, priorClosed, last
vars == <<state,event,hasScope,candidate,needsWithdrawal,seq,receipt,begun,revoked,unmounted,surface,unregistered,
          marked,stackClosed,importsDropped,registrationClosed,success,failed,closed,priorState,priorSeq,priorClosed,last>>
SafetyInit ==
  /\ Init /\ hasScope \in BOOLEAN /\ candidate \in BOOLEAN /\ needsWithdrawal \in BOOLEAN
  /\ candidate => hasScope
  /\ seq=0 /\ receipt=0 /\ begun=FALSE /\ revoked=FALSE /\ unmounted=FALSE /\ surface=FALSE /\ unregistered=FALSE
  /\ marked=FALSE /\ stackClosed=FALSE /\ importsDropped=FALSE /\ registrationClosed=FALSE
  /\ success=FALSE /\ failed=FALSE /\ closed=FALSE
  /\ priorState=state /\ priorSeq=0 /\ priorClosed=FALSE /\ last="init"
Start ==
  /\ state="Start" /\ Next /\ event'=CASE ~hasScope -> "DropImport" [] candidate -> "Prepare" [] OTHER -> "BeginRetirement"
  /\ seq'=1 /\ last'="start"
  /\ UNCHANGED <<receipt,begun,revoked,unmounted,surface,unregistered,marked,stackClosed,importsDropped,registrationClosed,success,failed,closed>>
Failed ==
  /\ Next /\ event'="Finish" /\ failed'=TRUE
  /\ UNCHANGED <<begun,revoked,unmounted,surface,unregistered,marked,stackClosed,importsDropped,registrationClosed,success>>
Prepare ==
  /\ state="Prepare"
  /\ Next /\ event'="BeginRetirement"
  /\ UNCHANGED <<begun,revoked,unmounted,surface,unregistered,marked,stackClosed,importsDropped,registrationClosed,success,failed>>
BeginRetire ==
  /\ state="BeginRetirement"
  /\ ( ( /\ needsWithdrawal /\ candidate /\ Next /\ event'="Revoke" )
       \/ ( /\ ~needsWithdrawal /\ Next /\ event'="CloseStack" ) )
  /\ begun'=TRUE
  /\ UNCHANGED <<revoked,unmounted,surface,unregistered,marked,stackClosed,importsDropped,registrationClosed,success,failed>>
Revoke ==
  /\ state="Revoke" /\ Next /\ event'="Unmount" /\ revoked'=TRUE
  /\ UNCHANGED <<begun,unmounted,surface,unregistered,marked,stackClosed,importsDropped,registrationClosed,success,failed>>
Unmount ==
  /\ state="Unmount" /\ Next /\ event'="WithdrawSurface" /\ unmounted'=TRUE
  /\ UNCHANGED <<begun,revoked,surface,unregistered,marked,stackClosed,importsDropped,registrationClosed,success,failed>>
Surface ==
  /\ state="WithdrawSurface" /\ Next /\ event'="Unregister" /\ surface'=TRUE
  /\ UNCHANGED <<begun,revoked,unmounted,unregistered,marked,stackClosed,importsDropped,registrationClosed,success,failed>>
Unregister ==
  /\ state="Unregister" /\ Next /\ event'="MarkWithdrawn" /\ unregistered'=TRUE
  /\ UNCHANGED <<begun,revoked,unmounted,surface,marked,stackClosed,importsDropped,registrationClosed,success,failed>>
Mark ==
  /\ state="MarkWithdrawn" /\ Next /\ event'="CloseStack" /\ marked'=TRUE
  /\ UNCHANGED <<begun,revoked,unmounted,surface,unregistered,stackClosed,importsDropped,registrationClosed,success,failed>>
Stack ==
  /\ state="CloseStack" /\ Next /\ event'="DropImport" /\ stackClosed'=TRUE
  /\ UNCHANGED <<begun,revoked,unmounted,surface,unregistered,marked,importsDropped,registrationClosed,success,failed>>
Import ==
  /\ state="DropImport"
  /\ Next /\ event'=(IF hasScope THEN "InspectRegistration" ELSE "Finish")
  /\ importsDropped'=TRUE /\ success'=~hasScope
  /\ UNCHANGED <<begun,revoked,unmounted,surface,unregistered,marked,stackClosed,registrationClosed,failed>>
Inspect ==
  /\ state="InspectRegistration" /\ Next /\ event'="CloseRegistration"
  /\ UNCHANGED <<begun,revoked,unmounted,surface,unregistered,marked,stackClosed,importsDropped,registrationClosed,success,failed>>
CloseReg ==
  /\ state="CloseRegistration" /\ Next /\ event'="Finish" /\ registrationClosed'=TRUE /\ success'=TRUE
  /\ UNCHANGED <<begun,revoked,unmounted,surface,unregistered,marked,stackClosed,importsDropped,failed>>
Settle ==
  /\ ~closed /\ state \notin {"Start","Done"}
  /\ receipt' \in 0..13 /\ receipt'=seq
  /\ (Failed \/ Prepare \/ BeginRetire \/ Revoke \/ Unmount \/ Surface \/ Unregister \/ Mark \/ Stack \/ Import \/ Inspect \/ CloseReg)
  /\ seq'=seq+1 /\ last'="settle" /\ UNCHANGED closed
Refuse ==
  /\ state \notin {"Start","Done"} /\ receipt' \in 0..13 /\ receipt'#seq /\ last'="refuse"
  /\ UNCHANGED <<state,event,seq,begun,revoked,unmounted,surface,unregistered,marked,stackClosed,importsDropped,registrationClosed,success,failed,closed>>
Close ==
  /\ ~closed /\ state="Done" /\ closed'=TRUE /\ last'="close"
  /\ UNCHANGED <<state,event,seq,receipt,begun,revoked,unmounted,surface,unregistered,marked,stackClosed,importsDropped,registrationClosed,success,failed>>
SafetyNext ==
  /\ (Start \/ Settle \/ Refuse \/ Close) /\ UNCHANGED <<hasScope,candidate,needsWithdrawal>>
  /\ priorState'=state /\ priorSeq'=seq /\ priorClosed'=closed
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
ExactReceipt == last="settle" => receipt=priorSeq /\ seq=priorSeq+1
RefusalPreserves == last="refuse" => state=priorState /\ seq=priorSeq
RevokeBeforeUnmount == unmounted => revoked
UnmountBeforeSurface == surface => unmounted
WithdrawBeforeUnregister == unregistered => surface
MarkAfterUnregister == marked => unregistered
StackAfterWithdrawal == stackClosed => begun /\ (~needsWithdrawal \/ marked)
ImportAfterStack == hasScope /\ importsDropped => stackClosed
CloseAfterImport == registrationClosed => importsDropped /\ stackClosed
NoEarlySuccess == success => importsDropped /\ (~hasScope \/ registrationClosed)
FailureStops == failed => state="Done" /\ ~success
TerminalBeforeClose == closed => state="Done"
NoLateCallback == priorClosed => closed /\ state=priorState /\ seq=priorSeq
====
