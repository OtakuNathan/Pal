---- MODULE LocalPeerRetirementSafety ----
EXTENDS Naturals
\* The ingress and outbox machines are the actual generated relations.
\* Slot occupancy keeps each physical owner alive until both joins.
VARIABLES i,ie,o,oe,l,le,slot,next,retiring,ih,oh,lh,hubRetired
I == INSTANCE DialogueIngressPhase WITH state <- i, event <- ie
O == INSTANCE SocketOutboxPhase WITH state <- o, event <- oe
L == INSTANCE DialogueIngressPhase WITH state <- l, event <- le
vars == <<i,ie,o,oe,l,le,slot,next,retiring,ih,oh,lh,hubRetired>>
Limit == 2
Init ==
  /\ I!Init /\ O!Init /\ l="Reading" /\ le="Start"
  /\ slot=0 /\ next=1 /\ retiring=FALSE /\ ih=0 /\ oh=0 /\ lh=1 /\ hubRetired=FALSE
Allocate ==
  /\ slot=0 /\ next<=Limit /\ l="Reading"
  /\ slot'=next /\ next'=next+1 /\ i'="Fresh" /\ ie'="NONE" /\ o'="Fresh" /\ oe'="NONE"
  /\ UNCHANGED <<l,le,retiring,ih,oh,lh,hubRetired>>
Start ==
  /\ slot#0 /\ ~retiring /\ I!Next /\ O!Next /\ ie'="Start" /\ oe'="Start"
  /\ ih'=1 /\ oh'=2 /\ UNCHANGED <<l,le,slot,next,retiring,lh,hubRetired>>
Retire ==
  /\ slot#0 /\ ~retiring /\ I!Next /\ O!Next /\ ie'="Close" /\ oe'="Close"
  /\ retiring'=TRUE /\ UNCHANGED <<l,le,slot,next,ih,oh,lh,hubRetired>>
InputCallback ==
  /\ i="Closing" /\ ih=1 /\ ih'=0
  /\ UNCHANGED <<i,ie,o,oe,l,le,slot,next,retiring,oh,lh,hubRetired>>
OutputCallback ==
  /\ o="Closing" /\ oh>0 /\ oh'=oh-1
  /\ UNCHANGED <<i,ie,o,oe,l,le,slot,next,retiring,ih,lh,hubRetired>>
InputJoin ==
  /\ ih=0 /\ I!Next /\ ie'="Joined"
  /\ UNCHANGED <<o,oe,l,le,slot,next,retiring,ih,oh,lh,hubRetired>>
OutputJoin ==
  /\ oh=0 /\ O!Next /\ oe'="Joined"
  /\ UNCHANGED <<i,ie,l,le,slot,next,retiring,ih,oh,lh,hubRetired>>
Reap ==
  /\ retiring /\ i="Closed" /\ o="Closed"
  /\ slot'=0 /\ retiring'=FALSE
  /\ UNCHANGED <<i,ie,o,oe,l,le,next,ih,oh,lh,hubRetired>>
Withdraw ==
  /\ L!Next /\ le'="Close"
  /\ UNCHANGED <<i,ie,o,oe,slot,next,retiring,ih,oh,lh,hubRetired>>
ListenerCallback ==
  /\ l="Closing" /\ lh=1 /\ lh'=0
  /\ UNCHANGED <<i,ie,o,oe,l,le,slot,next,retiring,ih,oh,hubRetired>>
ListenerJoin ==
  /\ lh=0 /\ slot=0 /\ L!Next /\ le'="Joined"
  /\ UNCHANGED <<i,ie,o,oe,slot,next,retiring,ih,oh,lh,hubRetired>>
HubRetire ==
  /\ l="Closed" /\ hubRetired'=TRUE
  /\ UNCHANGED <<i,ie,o,oe,l,le,slot,next,retiring,ih,oh,lh>>
Next == Allocate \/ Start \/ Retire \/ InputCallback \/ OutputCallback \/ InputJoin \/ OutputJoin \/ Reap \/ Withdraw \/ ListenerCallback \/ ListenerJoin \/ HubRetire
Spec == Init /\ [][Next]_vars
InputPhysicallyJoined == i="Closed" => ih=0
OutputPhysicallyJoined == o="Closed" => oh=0
SlotRetained == slot=0 => ih=0 /\ oh=0 /\ ~retiring
HubAfterPhysical == hubRetired => l="Closed" /\ lh=0 /\ slot=0 /\ ih=0 /\ oh=0
====
