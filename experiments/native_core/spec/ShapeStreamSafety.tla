---- MODULE ShapeStreamSafety ----
EXTENDS ShapeStreamPhase
VARIABLES authorized, prepared, lower, physical, last, priorLower
vars == <<state,event,authorized,prepared,lower,physical,last,priorLower>>
SafetyInit ==
  /\ Init /\ authorized=FALSE /\ prepared=TRUE /\ lower=FALSE
  /\ physical=FALSE /\ last="init" /\ priorLower=FALSE
Authorize ==
  /\ state="Prepared" /\ ~authorized /\ authorized'=TRUE /\ last'="authorize"
  /\ UNCHANGED <<state,event,prepared,lower,physical>>
Submit ==
  /\ state="Prepared" /\ authorized /\ prepared
  /\ Next /\ event'="Submit" /\ prepared'=FALSE /\ lower'=TRUE /\ last'="submit"
  /\ UNCHANGED <<authorized,physical>>
Refuse ==
  /\ state="Prepared" /\ authorized /\ Next /\ event'="Refuse"
  /\ prepared'=FALSE /\ last'="refuse"
  /\ UNCHANGED <<authorized,lower,physical>>
CancelPrepared ==
  /\ state \in {"Prepared","CancelPrepared"} /\ Next /\ event'="Cancel"
  /\ prepared'=FALSE /\ last'="cancel_prepared"
  /\ UNCHANGED <<authorized,lower,physical>>
CancelActive ==
  /\ state \in {"Submitted","Cancelling","TerminalStaged"} /\ Next /\ event'="Cancel"
  /\ last'="cancel_active"
  /\ UNCHANGED <<authorized,prepared,lower,physical>>
Stage ==
  /\ state="Submitted" /\ Next /\ event'="Stage"
  /\ last'="stage"
  /\ UNCHANGED <<authorized,prepared,lower,physical>>
Physical ==
  /\ lower /\ ~physical /\ physical'=TRUE /\ last'="physical"
  /\ UNCHANGED <<state,event,authorized,prepared,lower>>
JoinPrepared ==
  /\ state \in {"Prepared","CancelPrepared"} /\ Next /\ event'="Join"
  /\ prepared'=FALSE /\ last'="join_prepared"
  /\ UNCHANGED <<authorized,lower,physical>>
JoinActive ==
  /\ state \in {"Submitted","Cancelling","TerminalStaged"} /\ physical
  /\ Next /\ event'="Join" /\ lower'=FALSE /\ last'="join_active"
  /\ UNCHANGED <<authorized,prepared,physical>>
SafetyNext ==
  /\ (Authorize \/ Submit \/ Refuse \/ CancelPrepared \/ CancelActive \/ Stage \/ Physical \/ JoinPrepared \/ JoinActive)
  /\ priorLower'=lower
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
AuthorizedSubmit == lower => authorized
PreparedOwned == prepared = (state="Prepared")
LowerOwned == lower = (state \in {"Submitted","Cancelling","TerminalStaged"})
JoinedPhysical == (state="Joined" /\ last="join_active") => physical /\ priorLower
====
