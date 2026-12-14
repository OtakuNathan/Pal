---- MODULE DialogueIngressSafety ----
EXTENDS DialogueIngressPhase, Naturals, Sequences
\* Bounded owner-local mailbox abstraction. Units are ordered input
\* records rather than bytes; C++ framing and payload limits are tested
\* separately. The outstanding business receipt is independent of input
\* readiness. Physical handle/read completion is required at close.
Capacity == 3
Limit == 5
VARIABLES queue, offered, taken, busy, overlap, handle, pending
vars == <<state,event,queue,offered,taken,busy,overlap,handle,pending>>
SafetyInit ==
  /\ Init /\ queue = <<>> /\ offered=0 /\ taken = <<>>
  /\ busy=FALSE /\ overlap=FALSE /\ handle=FALSE /\ pending=FALSE
Start ==
  /\ Next /\ event'="Start" /\ handle'=TRUE
  /\ UNCHANGED <<queue,offered,taken,busy,overlap,pending>>
Arm ==
  /\ state="Reading" /\ handle /\ ~pending /\ Len(queue)<Capacity
  /\ pending'=TRUE
  /\ UNCHANGED <<state,event,queue,offered,taken,busy,overlap,handle>>
Receive ==
  /\ state="Reading" /\ pending /\ offered<Limit /\ Len(queue)<Capacity
  /\ offered'=offered+1 /\ queue'=Append(queue,offered') /\ pending'=FALSE
  /\ IF Len(queue')=Capacity THEN Next /\ event'="Pause" ELSE UNCHANGED <<state,event>>
  /\ UNCHANGED <<taken,busy,overlap,handle>>
Resume ==
  /\ Len(queue)<Capacity /\ Next /\ event'="Resume"
  /\ UNCHANGED <<queue,offered,taken,busy,overlap,handle,pending>>
Eof ==
  /\ pending /\ Next /\ event'="Eof" /\ pending'=FALSE
  /\ UNCHANGED <<queue,offered,taken,busy,overlap,handle>>
Fail ==
  /\ Next /\ event'="Fail"
  /\ UNCHANGED <<queue,offered,taken,busy,overlap,handle,pending>>
Take ==
  /\ state \in {"Reading","Paused","Ended","Failed"}
  /\ ~busy /\ Len(queue)>0
  /\ taken'=Append(taken,Head(queue)) /\ queue'=Tail(queue)
  /\ busy'=TRUE /\ overlap'=(overlap \/ busy)
  /\ UNCHANGED <<state,event,offered,handle,pending>>
BusinessJoin ==
  /\ busy /\ busy'=FALSE
  /\ UNCHANGED <<state,event,queue,offered,taken,overlap,handle,pending>>
Close ==
  /\ ~busy /\ Next /\ event'="Close"
  /\ UNCHANGED <<queue,offered,taken,busy,overlap,handle,pending>>
ReadJoin ==
  /\ state \in {"Failed","Closing"} /\ pending /\ pending'=FALSE
  /\ UNCHANGED <<state,event,queue,offered,taken,busy,overlap,handle>>
HandleJoin ==
  /\ state="Closing" /\ handle /\ ~pending /\ handle'=FALSE
  /\ UNCHANGED <<state,event,queue,offered,taken,busy,overlap,pending>>
Joined ==
  /\ ~handle /\ ~pending /\ Next /\ event'="Joined"
  /\ UNCHANGED <<queue,offered,taken,busy,overlap,handle,pending>>
SafetyNext == Start \/ Arm \/ Receive \/ Resume \/ Eof \/ Fail \/ Take \/
              BusinessJoin \/ Close \/ ReadJoin \/ HandleJoin \/ Joined
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
Bounded == Len(queue)<=Capacity
ReadingHasRoom == state="Reading" => Len(queue)<Capacity
FIFO == /\ Len(queue)+Len(taken)=offered
        /\ \A i \in 1..Len(taken): taken[i]=i
        /\ \A i \in 1..Len(queue): queue[i]=Len(taken)+i
NoBusinessOverlap == ~overlap
ClosedPhysically == state="Closed" => ~handle /\ ~pending
====
