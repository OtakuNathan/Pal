---- MODULE NativeMemoryCheckpointSafety ----
EXTENDS ResidentJournalSlot, Naturals
VARIABLES op, observed, bound, cursor, candidate, ready, clean,
          priorCursor, priorBound, priorObserved, last
Tables == 1..2
Cursors == 0..2
vars == <<state,event,op,observed,bound,cursor,candidate,ready,clean,
          priorCursor,priorBound,priorObserved,last>>
SafetyInit ==
  /\ Init /\ op="none" /\ observed=FALSE /\ bound=0 /\ cursor=0
  /\ candidate=[table|->0, revision|->0] /\ ready=FALSE /\ clean=FALSE
  /\ priorCursor=0 /\ priorBound=0 /\ priorObserved=FALSE /\ last="init"

Read ==
  /\ Next /\ event'="Admit" /\ op'="read"
  /\ observed'=FALSE /\ bound'=0 /\ cursor'=0 /\ last'="read"
  /\ UNCHANGED <<candidate,ready,clean>>
Save ==
  /\ Next /\ event'="Admit" /\ observed /\ op'="save"
  /\ \E t \in Tables, r \in Cursors:
       /\ (bound=0 \/ bound=t)
       /\ candidate'=[table|->t, revision|->r]
  /\ last'="save"
  /\ UNCHANGED <<observed,bound,cursor,ready,clean>>
Complete ==
  /\ state="Running" /\ ~ready /\ ready'=TRUE
  /\ clean' \in BOOLEAN /\ last'="complete"
  /\ UNCHANGED <<state,event,op,observed,bound,cursor,candidate>>
JoinRead ==
  /\ op="read" /\ ready /\ Next /\ event'="Join"
  /\ observed'=clean /\ cursor'=0
  /\ IF clean THEN bound' \in 0..2 ELSE bound'=0
  /\ op'="none" /\ ready'=FALSE /\ last'="join-read"
  /\ UNCHANGED <<candidate,clean>>
JoinSave ==
  /\ op="save" /\ ready /\ Next /\ event'="Join"
  /\ IF clean
       THEN /\ observed'=TRUE /\ bound'=candidate.table /\ cursor'=candidate.revision
       ELSE /\ observed'=FALSE /\ bound'=0 /\ cursor'=0
  /\ op'="none" /\ ready'=FALSE /\ last'="join-save"
  /\ UNCHANGED <<candidate,clean>>
Close ==
  /\ Next /\ event'="Close"
  /\ observed'=FALSE /\ bound'=0 /\ cursor'=0 /\ last'="close"
  /\ UNCHANGED <<op,candidate,ready,clean>>
SafetyNext ==
  /\ (Read \/ Save \/ Complete \/ JoinRead \/ JoinSave \/ Close)
  /\ priorCursor'=cursor /\ priorBound'=bound /\ priorObserved'=observed
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
AdvanceAfterJoined == cursor#priorCursor /\ cursor#0 => last="join-save" /\ clean
NoUnobservedWrite == last="save" => priorObserved
NoWrongGraph == last="save" => priorBound=0 \/ priorBound=candidate.table
FailureClearsObservation == last="join-save" /\ ~clean => ~observed /\ bound=0 /\ cursor=0
====
