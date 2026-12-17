---- MODULE RoundQueueSafety ----
EXTENDS RoundQueuePhase, Naturals
\* Bounded FIFO safety model for queued intermediate round checkpoints.
\* pending counts admitted lane writes not yet executed. committed is the lane
\* sequence after completed writes; visible is the owner-observed sequence and
\* advances only on a joined barrier or flush receipt.
VARIABLES pending, committed, visible, failed, last
Max == 2
MaxSeq == 3
vars == <<state,event,pending,committed,visible,failed,last>>
SafetyInit ==
  /\ Init /\ pending=0 /\ committed=0 /\ visible=0 /\ failed=FALSE /\ last="init"

QueueAccepted ==
  /\ state \in {"Empty","Queued"} /\ pending < Max
  /\ Next /\ event'="Queue"
  /\ pending'=pending+1 /\ last'="queue"
  /\ UNCHANGED <<committed,visible,failed>>

CompleteOk ==
  /\ pending > 0 /\ committed < MaxSeq
  /\ pending'=pending-1 /\ committed'=committed+1 /\ last'="complete-ok"
  /\ UNCHANGED <<state,event,visible,failed>>

CompleteFail ==
  /\ pending > 0
  /\ pending'=pending-1 /\ failed'=TRUE /\ last'="complete-fail"
  /\ UNCHANGED <<state,event,committed,visible>>

BarrierJoin ==
  /\ state="Queued" /\ pending=0 /\ ~failed /\ committed < MaxSeq
  /\ Next /\ event'="BarrierJoined"
  /\ committed'=committed+1 /\ visible'=committed+1 /\ last'="barrier-joined"
  /\ UNCHANGED <<pending,failed>>

FlushJoin ==
  /\ state="Queued" /\ pending=0 /\ ~failed
  /\ Next /\ event'="FlushJoined"
  /\ visible'=committed /\ last'="flush-joined"
  /\ UNCHANGED <<pending,committed,failed>>

StorageFailed ==
  /\ state="Queued" /\ pending=0 /\ failed
  /\ Next /\ event'="StorageFailed"
  /\ last'="storage-failed"
  /\ UNCHANGED <<pending,committed,visible,failed>>

Clear ==
  /\ state="Faulted"
  /\ Next /\ event'="Clear"
  /\ failed'=FALSE /\ last'="clear"
  /\ UNCHANGED <<pending,committed,visible>>

SafetyNext ==
  \/ QueueAccepted \/ CompleteOk \/ CompleteFail \/ BarrierJoin
  \/ FlushJoin \/ StorageFailed \/ Clear
SafetySpec == SafetyInit /\ [][SafetyNext]_vars

QueueBound == pending <= Max
VisibleBound == visible <= committed
JoinedDrained == (last \in {"barrier-joined","flush-joined"}) => pending=0
JoinedExposesAll == (last \in {"barrier-joined","flush-joined"}) => visible=committed
JoinedNoFailure == (last \in {"barrier-joined","flush-joined"}) => ~failed
====
