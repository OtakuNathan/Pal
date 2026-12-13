---- MODULE PaidHotProfileSafety ----
EXTENDS HumanResidentControlPhase, Naturals
\* Fixed hot-Compact profile continuation. Admission to Compact requires
\* the physical Identity receipt and no exact cancellation intent.
VARIABLES ticket, serial, joined, cancelled, admitted, last
vars == <<state,event,ticket,serial,joined,cancelled,admitted,last>>
SafetyInit ==
  /\ Init /\ ticket=0 /\ serial=1 /\ joined=TRUE
  /\ cancelled=FALSE /\ admitted=FALSE /\ last="init"
Start ==
  /\ Next /\ event'="ProfileQuery" /\ serial<=2
  /\ ticket'=serial /\ serial'=serial+1
  /\ joined'=FALSE /\ cancelled'=FALSE /\ admitted'=FALSE /\ last'="start"
Cancel ==
  /\ state="Profile" /\ ~cancelled
  /\ \E intent \in 1..2: intent=ticket
  /\ cancelled'=TRUE /\ last'="cancel"
  /\ UNCHANGED <<state,event,ticket,serial,joined,admitted>>
Join ==
  /\ state="Profile" /\ ~joined
  /\ \E receipt \in 1..2: receipt=ticket
  /\ joined'=TRUE /\ last'="join"
  /\ UNCHANGED <<state,event,ticket,serial,cancelled,admitted>>
Proceed ==
  /\ state="Profile" /\ joined /\ ~cancelled
  /\ Next /\ event'="ProfileCompact"
  /\ admitted'=TRUE /\ last'="proceed"
  /\ UNCHANGED <<ticket,serial,joined,cancelled>>
FinishProfile ==
  /\ state="Profile" /\ joined
  /\ Next /\ event'="Finish" /\ last'="finish-profile"
  /\ UNCHANGED <<ticket,serial,joined,cancelled,admitted>>
FinishCompact ==
  /\ state="Compact" /\ Next /\ event'="Finish" /\ last'="finish-compact"
  /\ UNCHANGED <<ticket,serial,joined,cancelled,admitted>>
Close ==
  /\ state="Idle" /\ Next /\ event'="Close" /\ last'="close"
  /\ UNCHANGED <<ticket,serial,joined,cancelled,admitted>>
SafetyNext == Start \/ Cancel \/ Join \/ Proceed \/ FinishProfile \/ FinishCompact \/ Close
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
NoAdmissionAfterCancel == admitted => ~cancelled
JoinBeforeAdmission == admitted => joined
JoinBeforeRelease == state \in {"Idle","Closed"} => joined
====
