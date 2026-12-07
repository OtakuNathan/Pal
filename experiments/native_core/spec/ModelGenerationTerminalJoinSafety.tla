---- MODULE ModelGenerationTerminalJoinSafety ----
EXTENDS ModelHostStreamPhase, Naturals
VARIABLES finish, joined, consumed, admissions, recovery, usedOwner, usedRoot
vars == <<state,event,finish,joined,consumed,admissions,recovery,usedOwner,usedRoot>>

SafetyInit ==
  /\ Init /\ finish="none" /\ joined=FALSE /\ consumed=FALSE
  /\ admissions=0 /\ recovery=FALSE /\ usedOwner=0 /\ usedRoot=0

Physical ==
  /\ Next
  /\ IF event'="PullJoined" /\ finish="none"
         THEN finish' \in {"none","stop","length","error"}
         ELSE UNCHANGED finish
  /\ joined'=(joined \/ event'="Join")
  /\ UNCHANGED <<consumed,admissions,recovery,usedOwner,usedRoot>>

TrySettle ==
  /\ finish#"none" /\ ~consumed
  /\ usedOwner' \in 1..2 /\ usedRoot' \in 1..2
  /\ consumed'=TRUE
  /\ IF joined /\ usedOwner'=1 /\ usedRoot'=1
         THEN /\ admissions'=admissions+1 /\ recovery'=(finish="length")
         ELSE UNCHANGED <<admissions,recovery>>
  /\ UNCHANGED <<state,event,finish,joined>>

SafetySpec == SafetyInit /\ [][Physical \/ TrySettle]_vars
PhysicalExact == joined => state="Closed"
AdmittedAfterJoin == admissions>0 => joined
ExactTerminal == admissions>0 => usedOwner=1 /\ usedRoot=1
RecoveryOnlyLength == recovery => admissions=1 /\ finish="length"
OneSettlement == admissions<=1
====
