---- MODULE PluginAttachSafety ----
EXTENDS PluginAttachPhase, Naturals
\* Bounded one-dependency/one-restoration refinement; callback facts
\* are nondeterministic receipts, never arbitrary plugin effects.
VARIABLES seq, receipt, depReady, blockersClear, selfOK, cleared, closed,
          priorState, priorSeq, priorClosed, last
vars == <<state,event,seq,receipt,depReady,blockersClear,selfOK,cleared,closed,
          priorState,priorSeq,priorClosed,last>>
SafetyInit ==
  /\ Init /\ seq=0 /\ receipt=0
  /\ depReady=FALSE /\ blockersClear=FALSE /\ selfOK=FALSE /\ cleared=FALSE /\ closed=FALSE
  /\ priorState=state /\ priorSeq=0 /\ priorClosed=FALSE /\ last="init"
Start ==
  /\ state="Start" /\ Next /\ event'="Dependency"
  /\ seq'=1 /\ last'="start"
  /\ UNCHANGED <<receipt,depReady,blockersClear,selfOK,cleared,closed>>
ProbeDependency ==
  /\ state="ProbeDependency"
  /\ ( /\ Next /\ event'="AttachDependency" /\ UNCHANGED depReady
       \/ /\ Next /\ event'="CheckBlockers" /\ depReady'=TRUE
       \/ /\ Next /\ event'="Finish" /\ UNCHANGED depReady )
  /\ UNCHANGED <<blockersClear,selfOK,cleared>>
AttachDependency ==
  /\ state="AttachDependency"
  /\ ( /\ Next /\ event'="CheckBlockers" /\ depReady'=TRUE
       \/ /\ Next /\ event'="Finish" /\ UNCHANGED depReady )
  /\ UNCHANGED <<blockersClear,selfOK,cleared>>
CheckBlockers ==
  /\ state="Blockers"
  /\ ( /\ Next /\ event'="AttachSelf" /\ blockersClear'=TRUE
       \/ /\ Next /\ event'="Finish" /\ UNCHANGED blockersClear )
  /\ UNCHANGED <<depReady,selfOK,cleared>>
AttachSelf ==
  /\ state="AttachSelf"
  /\ ( /\ Next /\ event'="ListRestore" /\ selfOK'=TRUE
       \/ /\ Next /\ event'="Finish" /\ UNCHANGED selfOK )
  /\ UNCHANGED <<depReady,blockersClear,cleared>>
ListRestore ==
  /\ state="RestoreList" /\ Next /\ event' \in {"ProbeRestore","Finish"}
  /\ UNCHANGED <<depReady,blockersClear,selfOK,cleared>>
ProbeRestore ==
  /\ state="ProbeRestore" /\ Next /\ event' \in {"Clear","Finish"}
  /\ UNCHANGED <<depReady,blockersClear,selfOK,cleared>>
ClearSuspension ==
  /\ state="ClearSuspension"
  /\ ( /\ Next /\ event'="Restore" /\ cleared'=TRUE
       \/ /\ Next /\ event'="Finish" /\ UNCHANGED cleared )
  /\ UNCHANGED <<depReady,blockersClear,selfOK>>
AttachRestore ==
  /\ state="AttachRestore" /\ Next /\ event'="Finish"
  /\ UNCHANGED <<depReady,blockersClear,selfOK,cleared>>
Settle ==
  /\ ~closed /\ state \notin {"Start","Done"}
  /\ receipt' \in 0..10 /\ receipt'=seq
  /\ (ProbeDependency \/ AttachDependency \/ CheckBlockers \/ AttachSelf
      \/ ListRestore \/ ProbeRestore \/ ClearSuspension \/ AttachRestore)
  /\ seq'=seq+1 /\ last'="settle" /\ UNCHANGED closed
Refuse ==
  /\ state \notin {"Start","Done"}
  /\ receipt' \in 0..10 /\ receipt'#seq
  /\ last'="refuse"
  /\ UNCHANGED <<state,event,seq,depReady,blockersClear,selfOK,cleared,closed>>
Close ==
  /\ ~closed /\ ( (state="Done" /\ UNCHANGED <<state,event>>)
                    \/ (Next /\ event'="Abort") )
  /\ closed'=TRUE /\ last'="close"
  /\ UNCHANGED <<seq,receipt,depReady,blockersClear,selfOK,cleared>>
SafetyNext ==
  /\ (Start \/ Settle \/ Refuse \/ Close)
  /\ priorState'=state /\ priorSeq'=seq /\ priorClosed'=closed
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
ExactReceipt == last="settle" => receipt=priorSeq /\ seq=priorSeq+1
RefusalPreserves == last="refuse" => state=priorState /\ seq=priorSeq
DependencyBeforeBlockers == state \in {"Blockers","AttachSelf","RestoreList","ProbeRestore","ClearSuspension","AttachRestore"} => depReady
BlockersBeforeSelf == state \in {"AttachSelf","RestoreList","ProbeRestore","ClearSuspension","AttachRestore"} => blockersClear
SelfBeforeRestore == state \in {"RestoreList","ProbeRestore","ClearSuspension","AttachRestore"} => selfOK
ClearBeforeRestore == state="AttachRestore" => cleared
ClosedTerminal == closed => state="Done"
NoLateCallback == priorClosed => closed /\ state=priorState /\ seq=priorSeq
====
