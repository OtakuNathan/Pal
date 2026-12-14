---- MODULE DialogueParallelSideSafety ----
EXTENDS Naturals
VARIABLES main, mainEvent, side, sideEvent, mainCredit, sideCredit,
          nextMain, nextSide, claimed, checkpoint, priorCheckpoint, last,
          priorMain, priorSide
M == INSTANCE DialoguePhase WITH state <- main, event <- mainEvent
S == INSTANCE SideQuestionPhase WITH state <- side, event <- sideEvent
Limit == 5
NoTicket == <<"none",0>>
vars == <<main,mainEvent,side,sideEvent,mainCredit,sideCredit,nextMain,nextSide,
          claimed,checkpoint,priorCheckpoint,last,priorMain,priorSide>>
Init ==
  /\ main="Ready" /\ mainEvent="NONE" /\ S!Init
  /\ mainCredit=NoTicket /\ sideCredit=NoTicket /\ nextMain=1 /\ nextSide=1
  /\ claimed=NoTicket /\ last="init" /\ checkpoint=0 /\ priorCheckpoint=0
  /\ priorMain=NoTicket /\ priorSide=NoTicket
MainBegin ==
  /\ main="Ready" /\ side#"Faulted" /\ mainCredit=NoTicket
  /\ M!Next /\ mainEvent'="Begin" /\ last'="main-begin"
  /\ UNCHANGED <<side,sideEvent,mainCredit,sideCredit,nextMain,nextSide,claimed,checkpoint>>
MainBoundary ==
  /\ mainCredit=NoTicket /\ M!Next /\ mainEvent'\in {"RecordOpened","OpeningSaveJoined","OpeningSaveRefused","PrepareRecord","Prepared","DraftReady","AcceptDraft","CloseRecord","RoundSaveJoined","RoundSaveRefused"}
  /\ last'="main-boundary"
  /\ UNCHANGED <<side,sideEvent,mainCredit,sideCredit,nextMain,nextSide,claimed,checkpoint>>
MainArm ==
  /\ mainCredit=NoTicket /\ nextMain<=Limit /\ M!Next
  /\ mainEvent'\in {"SaveOpening","Measure","Open","Observe","Join","SaveRound","Save"}
  /\ mainCredit' = <<"main",nextMain>> /\ nextMain'=nextMain+1 /\ last'="main-arm"
  /\ UNCHANGED <<side,sideEvent,sideCredit,nextSide,claimed,checkpoint>>
MainTake ==
  /\ mainCredit#NoTicket
  /\ \E ticket \in {"main","side"} \X (1..Limit):
       /\ ticket=mainCredit /\ claimed'=ticket
  /\ mainCredit'=NoTicket /\ last'="main-take"
  /\ checkpoint'=IF main\in {"SavingOpening","SealingRound","Saving"} THEN checkpoint+1 ELSE checkpoint
  /\ UNCHANGED <<main,mainEvent,side,sideEvent,sideCredit,nextMain,nextSide>>
MainFinish ==
  /\ mainCredit=NoTicket /\ M!Next /\ mainEvent'="Finish"
  /\ last'="main-finish"
  /\ UNCHANGED <<side,sideEvent,mainCredit,sideCredit,nextMain,nextSide,claimed,checkpoint>>
Exclusive ==
  /\ main="Ready" /\ side="Idle" /\ mainCredit=NoTicket /\ sideCredit=NoTicket
  /\ M!Next /\ mainEvent'="Control" /\ last'="exclusive"
  /\ UNCHANGED <<side,sideEvent,mainCredit,sideCredit,nextMain,nextSide,claimed,checkpoint>>
SideBegin ==
  /\ main\in {"Ready","OpenedRecord","SavingOpening","OpeningSettled","Preparing","Prepared","Opening","Observing","Joining","Draft","ClosingRecord","SealingRound","RoundSettled","Saving"}
  /\ sideCredit=NoTicket /\ S!Next /\ sideEvent'="Begin" /\ last'="side-begin"
  /\ UNCHANGED <<main,mainEvent,mainCredit,sideCredit,nextMain,nextSide,claimed,checkpoint>>
SideArm ==
  /\ sideCredit=NoTicket /\ nextSide<=Limit /\ S!Next
  /\ sideEvent'\in {"Measure","Open","Observe","Join","ReadBatch"}
  /\ sideCredit' = <<"side",nextSide>> /\ nextSide'=nextSide+1 /\ last'="side-arm"
  /\ UNCHANGED <<main,mainEvent,mainCredit,nextMain,claimed,checkpoint>>
SideTake ==
  /\ sideCredit#NoTicket
  /\ \E ticket \in {"main","side"} \X (1..Limit):
       /\ ticket=sideCredit /\ claimed'=ticket
  /\ sideCredit'=NoTicket /\ last'="side-take"
  /\ UNCHANGED <<main,mainEvent,side,sideEvent,mainCredit,nextMain,nextSide,checkpoint>>
SideFinish ==
  /\ sideCredit=NoTicket /\ S!Next /\ sideEvent'\in {"Finish","Fault","Resume"} /\ last'="side-finish"
  /\ UNCHANGED <<main,mainEvent,mainCredit,sideCredit,nextMain,nextSide,claimed,checkpoint>>
Next ==
  /\ (MainBegin \/ MainBoundary \/ MainArm \/ MainTake \/ MainFinish \/ Exclusive \/ SideBegin \/ SideArm \/ SideTake \/ SideFinish)
  /\ priorMain'=mainCredit /\ priorSide'=sideCredit /\ priorCheckpoint'=checkpoint
Spec == Init /\ [][Next]_vars
ExactMain == last="main-take" => claimed=priorMain /\ sideCredit=priorSide
ExactSide == last="side-take" => claimed=priorSide /\ mainCredit=priorMain
ExclusiveSeparated == main="Controlling" => side="Idle"
SideNoPublication == last\in {"side-begin","side-arm","side-take","side-finish"} => checkpoint=priorCheckpoint
NoCreditInIdle == (main="Ready" => mainCredit=NoTicket) /\ (side="Idle" => sideCredit=NoTicket)
====
