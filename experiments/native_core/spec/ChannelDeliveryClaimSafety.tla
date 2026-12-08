---- MODULE ChannelDeliveryClaimSafety ----
EXTENDS ChannelDeliveryClaimPhase, Naturals, Sequences

(* Queue values stand for distinct slot versions. The real owner validates
   sequence, version, exact token and payload; data guards and UTF-8 size
   accounting are exercised by the independent native driver. *)
VARIABLES queue, fresh, ticket, serial, pinned, attempted, last,
          previousQueue, previousTicket, previousPinned
vars == <<state,event,queue,fresh,ticket,serial,pinned,attempted,last,
          previousQueue,previousTicket,previousPinned>>

SafetyInit ==
  /\ Init /\ queue = << >> /\ fresh=0 /\ ticket=0 /\ serial=0 /\ pinned=0
  /\ attempted=0 /\ last="init"
  /\ previousQueue = << >> /\ previousTicket=0 /\ previousPinned=0

Grow ==
  /\ fresh<4 /\ Len(queue)<3
  /\ queue'=Append(queue,fresh+1) /\ fresh'=fresh+1
  /\ UNCHANGED <<state,event,ticket,serial,pinned>>
  /\ attempted'=0 /\ last'="grow"

Merge ==
  /\ fresh<4 /\ Len(queue)>0
  /\ (state="Idle" \/ Len(queue)>1)
  /\ queue'=[queue EXCEPT ![Len(queue)]=fresh+1] /\ fresh'=fresh+1
  /\ UNCHANGED <<state,event,ticket,serial,pinned>>
  /\ attempted'=0 /\ last'="merge"

Discard ==
  /\ Len(queue)>0
  /\ \E i \in 1..Len(queue):
       /\ (state="Idle" \/ i>1)
       /\ queue'=SubSeq(queue,1,i-1) \o SubSeq(queue,i+1,Len(queue))
  /\ UNCHANGED <<state,event,fresh,ticket,serial,pinned>>
  /\ attempted'=0 /\ last'="discard"

ClaimHead ==
  /\ serial<3 /\ Len(queue)>0 /\ Next /\ event'="Claim"
  /\ pinned'=Head(queue) /\ serial'=serial+1 /\ ticket'=serial'
  /\ UNCHANGED <<queue,fresh>> /\ attempted'=0 /\ last'="claim"

AcceptHead ==
  /\ Next /\ event'="Accept" /\ Len(queue)>0 /\ Head(queue)=pinned
  /\ \E pin \in 1..3:
       /\ pin=ticket /\ attempted'=pin
  /\ queue'=Tail(queue) /\ ticket'=0 /\ pinned'=0
  /\ UNCHANGED <<serial,fresh>> /\ last'="accept"

RetainHead ==
  /\ Next /\ event'="Retain"
  /\ \E pin \in 1..3:
       /\ pin=ticket /\ attempted'=pin
  /\ UNCHANGED <<queue,serial,fresh>> /\ ticket'=0 /\ pinned'=0
  /\ last'="retain"

RetryHead ==
  /\ Next /\ event'="Retry" /\ Len(queue)>0 /\ Head(queue)=pinned /\ fresh<4
  /\ \E pin \in 1..3:
       /\ pin=ticket /\ attempted'=pin
  /\ queue'=Append(Tail(queue),fresh+1) /\ fresh'=fresh+1
  /\ ticket'=0 /\ pinned'=0 /\ UNCHANGED serial /\ last'="retry"

Stale ==
  /\ state="InFlight"
  /\ \E pin \in 1..3:
       /\ pin#ticket /\ attempted'=pin
  /\ UNCHANGED <<state,event,queue,fresh,ticket,serial,pinned>>
  /\ last'="stale"

SafetyNext ==
  /\ (Grow \/ Merge \/ Discard \/ ClaimHead \/ AcceptHead \/ RetainHead \/ RetryHead \/ Stale)
  /\ previousQueue'=queue /\ previousTicket'=ticket /\ previousPinned'=pinned

SafetySpec == SafetyInit /\ [][SafetyNext]_vars

ExactClaim ==
  /\ (state="InFlight") <=> (ticket#0)
  /\ state="InFlight" => Len(queue)>0 /\ Head(queue)=pinned
AcceptExact ==
  last="accept" => /\ attempted=previousTicket /\ attempted#0
                    /\ Head(previousQueue)=previousPinned /\ queue=Tail(previousQueue)
RetainExact ==
  last="retain" => /\ attempted=previousTicket /\ attempted#0 /\ queue=previousQueue
RetryExact ==
  last="retry" => /\ attempted=previousTicket /\ attempted#0
                   /\ Head(previousQueue)=previousPinned
                   /\ queue=Append(Tail(previousQueue),fresh)
                   /\ Len(queue)=Len(previousQueue)
StalePreservesClaim ==
  last="stale" => /\ queue=previousQueue /\ ticket=previousTicket /\ pinned=previousPinned
====
