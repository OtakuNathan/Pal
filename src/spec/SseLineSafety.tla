---- MODULE SseLineSafety ----
EXTENDS SseLinePhase, Naturals
VARIABLES lines, last, priorLines, priorState
Limit == 3
vars == <<state,event,lines,last,priorLines,priorState>>
SafetyInit ==
  /\ Init /\ lines=0 /\ last="init" /\ priorLines=0 /\ priorState=state
CRLine ==
  /\ state="Line" /\ lines<Limit /\ Next /\ event'="CR"
  /\ lines'=lines+1 /\ last'="cr"
LFLine ==
  /\ state="Line" /\ lines<Limit /\ Next /\ event'="LF"
  /\ lines'=lines+1 /\ last'="lf"
IgnoredLF ==
  /\ state="AfterCR" /\ Next /\ event'="Resume"
  /\ lines'=lines /\ last'="ignored_lf"
NextByte ==
  /\ state="AfterCR" /\ Next /\ event'="Resume"
  /\ lines'=lines /\ last'="byte"
Fault ==
  /\ Next /\ event'="Fault" /\ last'="fault"
  /\ UNCHANGED lines
Rejected ==
  /\ state="Failed" /\ last'="rejected"
  /\ UNCHANGED <<state,event,lines>>
SafetyNext ==
  /\ (CRLine \/ LFLine \/ IgnoredLF \/ NextByte \/ Fault \/ Rejected)
  /\ priorLines'=lines /\ priorState'=state
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
CRLFSingleLine == last="ignored_lf" => lines=priorLines
LineEndingCounts == last \in {"cr","lf"} => lines=priorLines+1
FailedTerminal == priorState="Failed" => state="Failed"
====
