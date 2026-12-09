---- MODULE PluginBatchSafety ----
EXTENDS PluginBatchPhase, Naturals
\* Two ordered members; startup continues after ordinary attach failure,
\* detach/shutdown stops at the first refused physical receipt.
VARIABLES mode, index, seq, receipt, probed, suspended, childDone, rootDone,
          failed, verified, success, closed, priorState, priorSeq, priorClosed, last
vars == <<state,event,mode,index,seq,receipt,probed,suspended,childDone,rootDone,failed,verified,success,closed,
          priorState,priorSeq,priorClosed,last>>
SafetyInit ==
  /\ Init /\ mode \in {"startup","detach","shutdown"}
  /\ index=0 /\ seq=0 /\ receipt=0
  /\ probed=FALSE /\ suspended=FALSE /\ childDone=FALSE /\ rootDone=FALSE
  /\ failed=FALSE /\ verified=FALSE /\ success=FALSE /\ closed=FALSE
  /\ priorState=state /\ priorSeq=0 /\ priorClosed=FALSE /\ last="init"
Start ==
  /\ state="Start" /\ ~closed
  /\ Next /\ event'=CASE mode="startup" -> "Probe" [] mode="detach" -> "Suspend" [] OTHER -> "Detach"
  /\ seq'=1 /\ last'="start"
  /\ UNCHANGED <<index, receipt,probed,suspended,childDone,rootDone,failed,verified,success,closed>>
StartupNext ==
  /\ index'=index+1 /\ probed'=FALSE
  /\ ( /\ index=0 /\ Next /\ event'="Probe" /\ UNCHANGED success
       \/ /\ index=1 /\ Next /\ event'="Finish" /\ success'=TRUE )
Probe ==
  /\ state="Probe" /\ mode="startup"
  /\ ( /\ Next /\ event'="Attach" /\ probed'=TRUE /\ UNCHANGED <<index,success>>
       \/ StartupNext )
  /\ UNCHANGED <<suspended,childDone,rootDone,failed,verified>>
Attach ==
  /\ state="Attach" /\ mode="startup" /\ probed
  /\ StartupNext
  /\ UNCHANGED <<suspended,childDone,rootDone,failed,verified>>
Suspend ==
  /\ state="Suspend" /\ mode="detach" /\ index=0
  /\ Next /\ event'="Detach" /\ suspended'=TRUE
  /\ UNCHANGED <<index,probed,childDone,rootDone,failed,verified,success>>
Detach ==
  /\ state="Detach" /\ mode \in {"detach","shutdown"}
  /\ ( ( /\ Next /\ event'="Finish" /\ failed'=TRUE
          /\ UNCHANGED <<index,childDone,rootDone,success>> )
       \/ ( /\ index=0 /\ Next /\ event'="Detach" /\ index'=1 /\ childDone'=TRUE
             /\ UNCHANGED <<rootDone,failed,success>> )
       \/ ( /\ index=1 /\ index'=2 /\ rootDone'=TRUE
             /\ ( /\ mode="shutdown" /\ Next /\ event'="Verify" /\ UNCHANGED success
                  \/ /\ mode="detach" /\ Next /\ event'="Finish" /\ success'=TRUE )
             /\ UNCHANGED <<childDone,failed>> ) )
  /\ UNCHANGED <<probed,suspended,verified>>
Verify ==
  /\ state="VerifyEmpty" /\ mode="shutdown" /\ Next /\ event'="Finish"
  /\ verified' \in BOOLEAN /\ success'=verified'
  /\ UNCHANGED <<index,probed,suspended,childDone,rootDone,failed>>
Settle ==
  /\ ~closed /\ state \notin {"Start","Done"}
  /\ receipt' \in 0..8 /\ receipt'=seq
  /\ (Probe \/ Attach \/ Suspend \/ Detach \/ Verify)
  /\ seq'=seq+1 /\ last'="settle" /\ UNCHANGED closed
Refuse ==
  /\ state \notin {"Start","Done"}
  /\ receipt' \in 0..8 /\ receipt'#seq /\ last'="refuse"
  /\ UNCHANGED <<state,event,index,seq,probed,suspended,childDone,rootDone,failed,verified,success,closed>>
Close ==
  /\ ~closed /\ ( (state="Done" /\ UNCHANGED <<state,event>>)
                    \/ (Next /\ event'="Abort") )
  /\ closed'=TRUE /\ last'="close"
  /\ UNCHANGED <<index,seq,receipt,probed,suspended,childDone,rootDone,failed,verified,success>>
SafetyNext ==
  /\ (Start \/ Settle \/ Refuse \/ Close)
  /\ UNCHANGED mode /\ priorState'=state /\ priorSeq'=seq /\ priorClosed'=closed
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
ExactReceipt == last="settle" => receipt=priorSeq /\ seq=priorSeq+1
RefusalPreserves == last="refuse" => state=priorState /\ seq=priorSeq
ProbeBeforeAttach == state="Attach" => probed
SuspendBeforeDetach == mode="detach" /\ state="Detach" => suspended
DependentsFirst == mode \in {"detach","shutdown"} /\ index>0 => childDone
VerifyAfterJoin == state="VerifyEmpty" => childDone /\ rootDone
ShutdownSuccess == mode="shutdown" /\ success => verified /\ childDone /\ rootDone
FailureStops == failed => state="Done" /\ ~success
ClosedTerminal == closed => state="Done"
NoLateCallback == priorClosed => closed /\ state=priorState /\ seq=priorSeq
====
