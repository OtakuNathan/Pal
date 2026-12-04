---- MODULE ModelSocketStreamSafety ----
EXTENDS ModelSocketStreamPhase
VARIABLES socket, pending, physical, sent, terminal, success, safeJoin
vars == <<state,event,socket,pending,physical,sent,terminal,success,safeJoin>>
SafetyInit ==
  /\ Init /\ socket=FALSE /\ pending=FALSE /\ physical=FALSE
  /\ sent=FALSE /\ terminal=FALSE /\ success=FALSE /\ safeJoin=TRUE
BeginOpen ==
  /\ Next /\ event' \in {"BeginOpen","BeginProbe"}
  /\ socket'=TRUE /\ pending'=TRUE /\ physical'=FALSE
  /\ UNCHANGED <<sent,terminal,success,safeJoin>>
BeginSend ==
  /\ socket /\ Next /\ event'="BeginSend"
  /\ pending'=TRUE /\ physical'=FALSE
  /\ UNCHANGED <<socket,sent,terminal,success,safeJoin>>
BeginReceive ==
  /\ socket /\ sent /\ Next /\ event'="BeginReceive"
  /\ pending'=TRUE /\ physical'=FALSE
  /\ UNCHANGED <<socket,sent,terminal,success,safeJoin>>
Physical ==
  /\ pending /\ ~physical
  /\ physical'=TRUE
  /\ UNCHANGED <<state,event,socket,pending,sent,terminal,success,safeJoin>>
OpenJoined ==
  /\ physical /\ Next /\ event' \in {"OpenJoined","ProbeJoined"}
  /\ pending'=FALSE /\ physical'=FALSE
  /\ safeJoin'=(safeJoin /\ physical)
  /\ UNCHANGED <<socket,sent,terminal,success>>
ProbeMiss ==
  /\ physical /\ Next /\ event'="ProbeMiss"
  /\ socket'=FALSE /\ pending'=FALSE /\ physical'=FALSE
  /\ safeJoin'=(safeJoin /\ physical)
  /\ UNCHANGED <<sent,terminal,success>>
SendJoined ==
  /\ physical /\ Next /\ event'="SendJoined"
  /\ pending'=FALSE /\ physical'=FALSE /\ sent'=TRUE
  /\ safeJoin'=(safeJoin /\ physical)
  /\ UNCHANGED <<socket,terminal,success>>
MessageJoined ==
  /\ physical /\ Next /\ event'="MessageJoined"
  /\ pending'=FALSE /\ physical'=FALSE
  /\ safeJoin'=(safeJoin /\ physical)
  /\ UNCHANGED <<socket,sent,terminal,success>>
Stage ==
  /\ physical /\ Next /\ event'="Stage"
  /\ pending'=FALSE /\ physical'=FALSE /\ terminal' \in BOOLEAN
  /\ safeJoin'=(safeJoin /\ physical)
  /\ UNCHANGED <<socket,sent,success>>
Retry ==
  /\ physical /\ Next /\ event'="Retry"
  /\ pending'=FALSE /\ physical'=FALSE /\ sent'=FALSE
  /\ safeJoin'=(safeJoin /\ physical)
  /\ UNCHANGED <<socket,terminal,success>>
Fail ==
  /\ (~pending \/ physical) /\ Next /\ event'="Fail"
  /\ socket'=FALSE /\ pending'=FALSE /\ physical'=FALSE /\ terminal'=FALSE
  /\ safeJoin'=(safeJoin /\ (~pending \/ physical))
  /\ UNCHANGED <<sent,success>>
Cancel ==
  /\ Next /\ event'="Cancel"
  /\ socket'=FALSE /\ terminal'=FALSE
  /\ UNCHANGED <<pending,physical,sent,success,safeJoin>>
Join ==
  /\ (~pending \/ physical) /\ Next /\ event'="Join"
  /\ socket'=FALSE /\ pending'=FALSE /\ physical'=FALSE
  /\ success'=terminal
  /\ safeJoin'=(safeJoin /\ (~pending \/ physical))
  /\ UNCHANGED <<sent,terminal>>
SafetyNext == BeginOpen \/ BeginSend \/ BeginReceive \/ Physical \/ OpenJoined \/ ProbeMiss \/ SendJoined \/ MessageJoined \/ Stage \/ Retry \/ Fail \/ Cancel \/ Join
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
PendingExact == pending = (state \in {"Opening","Probing","Sending","Receiving","CancelPending"})
SocketExact == socket = (state \in {"Opening","Probing","ReadyToSend","Sending","ReadyToReceive","Receiving","TerminalStaged"})
PhysicalJoined == safeJoin
SendBeforeReceive == state \in {"ReadyToReceive","Receiving","TerminalStaged"} => sent
SuccessExact == success => (state="Joined" /\ sent /\ terminal /\ ~pending /\ ~socket)
====
