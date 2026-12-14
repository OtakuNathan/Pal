---- MODULE LocalHumanSocketSafety ----
EXTENDS DialogueIngressPhase, Naturals, FiniteSets
\* The listener owns successful connection scopes. One admitted human
\* operation may preview on its exact scope before terminal admission.
\* Disjoint terminal outboxes continue independently.
Capacity == 2
ScopeLimit == 3
RequestLimit == 3
NoRoute == [scope |-> 0, request |-> 0]
VARIABLES listener, peers, retired, scope, request, pending, preview, outbox, expected, delivered, interrupt, stopTarget
vars == <<state,event,listener,peers,retired,scope,request,pending,preview,outbox,expected,delivered,interrupt,stopTarget>>
HasBatch(p) == \E r \in outbox: r.scope=p
SafetyInit ==
  /\ Init /\ listener=FALSE /\ peers={} /\ retired={}
  /\ scope=0 /\ request=0 /\ pending=NoRoute /\ preview=NoRoute /\ outbox={}
  /\ expected=NoRoute /\ delivered=NoRoute /\ interrupt=NoRoute /\ stopTarget=NoRoute
Start ==
  /\ Next /\ event'="Start" /\ listener'=TRUE
  /\ UNCHANGED <<peers,retired,scope,request,pending,preview,outbox,expected,delivered,interrupt,stopTarget>>
Notify ==
  /\ listener /\ Next /\ event'="Pause"
  /\ UNCHANGED <<listener,peers,retired,scope,request,pending,preview,outbox,expected,delivered,interrupt,stopTarget>>
Accept ==
  /\ state="Paused"
  /\ Cardinality(peers)<Capacity /\ scope<ScopeLimit
  /\ scope'=scope+1 /\ peers'=peers \cup {scope'}
  /\ UNCHANGED <<state,event,listener,retired,request,pending,preview,outbox,expected,delivered,interrupt,stopTarget>>
Resume ==
  /\ Cardinality(peers)<Capacity /\ Next /\ event'="Resume"
  /\ UNCHANGED <<listener,peers,retired,scope,request,pending,preview,outbox,expected,delivered,interrupt,stopTarget>>
Admit ==
  /\ state \in {"Reading","Paused"} /\ pending=NoRoute /\ request<RequestLimit
  /\ \E p \in peers:
      /\ ~HasBatch(p)
      /\ request'=request+1 /\ pending'=[scope |-> p, request |-> request']
  /\ UNCHANGED <<state,event,listener,peers,retired,scope,preview,outbox,expected,delivered,interrupt,stopTarget>>
Preview ==
  /\ ~HasBatch(pending.scope) /\ pending.scope#interrupt.scope
  /\ pending#NoRoute /\ pending.scope \in peers /\ preview=NoRoute /\ stopTarget=NoRoute
  /\ preview'=pending
  /\ UNCHANGED <<state,event,listener,peers,retired,scope,request,pending,outbox,expected,delivered,interrupt,stopTarget>>
PreviewJoin ==
  /\ preview#NoRoute /\ preview'=NoRoute
  /\ UNCHANGED <<state,event,listener,peers,retired,scope,request,pending,outbox,expected,delivered,interrupt,stopTarget>>
PreviewFail ==
  /\ preview#NoRoute
  /\ peers'=peers \ {preview.scope} /\ retired'=retired \cup {preview.scope}
  /\ preview'=NoRoute
  /\ UNCHANGED <<state,event,listener,scope,request,pending,outbox,expected,delivered,interrupt,stopTarget>>
InterruptAdmit ==
  /\ pending#NoRoute /\ interrupt=NoRoute /\ request<RequestLimit
  /\ \E p \in peers:
      /\ p#preview.scope /\ ~HasBatch(p)
      /\ request'=request+1 /\ interrupt'=[scope |-> p, request |-> request']
  /\ UNCHANGED <<state,event,listener,peers,retired,scope,pending,preview,outbox,expected,delivered,stopTarget>>
InterruptAck ==
  /\ interrupt#NoRoute
  /\ stopTarget' \in {stopTarget,pending}
  /\ outbox'=outbox \cup {interrupt} /\ interrupt'=NoRoute
  /\ UNCHANGED <<state,event,listener,peers,retired,scope,request,pending,preview,expected,delivered>>
InterruptDrop ==
  /\ interrupt#NoRoute
  /\ stopTarget' \in {stopTarget,pending}
  /\ peers'=peers \ {interrupt.scope} /\ retired'=retired \cup {interrupt.scope}
  /\ interrupt'=NoRoute
  /\ UNCHANGED <<state,event,listener,scope,request,pending,preview,outbox,expected,delivered>>
Enqueue ==
  /\ pending#NoRoute /\ pending.scope \in peers /\ interrupt=NoRoute /\ ~HasBatch(pending.scope)
  /\ outbox'=outbox \cup {pending} /\ pending'=NoRoute /\ preview'=NoRoute /\ stopTarget'=NoRoute
  /\ UNCHANGED <<state,event,listener,peers,retired,scope,request,expected,delivered,interrupt>>
Deliver ==
  /\ \E r \in outbox:
      /\ expected'=r /\ delivered'=r /\ outbox'=outbox \ {r}
  /\ UNCHANGED <<state,event,listener,peers,retired,scope,request,pending,preview,interrupt,stopTarget>>
Drop ==
  /\ \E r \in outbox:
      /\ peers'=peers \ {r.scope} /\ retired'=retired \cup {r.scope}
      /\ outbox'=outbox \ {r}
  /\ UNCHANGED <<state,event,listener,scope,request,pending,preview,expected,delivered,interrupt,stopTarget>>
RefuseAdmission ==
  /\ ~HasBatch(pending.scope)
  /\ pending#NoRoute /\ pending.scope \in (peers \cup retired) /\ preview=NoRoute /\ interrupt=NoRoute
  /\ peers'=peers \ {pending.scope} /\ retired'=retired \cup {pending.scope}
  /\ pending'=NoRoute /\ stopTarget'=NoRoute
  /\ UNCHANGED <<state,event,listener,scope,request,preview,outbox,expected,delivered,interrupt>>
PeerJoin ==
  /\ pending=NoRoute /\ state \in {"Reading","Paused","Failed","Closing"}
  /\ \E p \in peers:
      /\ ~HasBatch(p)
      /\ peers'=peers \ {p} /\ retired'=retired \cup {p}
  /\ UNCHANGED <<state,event,listener,scope,request,pending,preview,outbox,expected,delivered,interrupt,stopTarget>>
Fail ==
  /\ Next /\ event'="Fail"
  /\ UNCHANGED <<listener,peers,retired,scope,request,pending,preview,outbox,expected,delivered,interrupt,stopTarget>>
Close ==
  /\ pending=NoRoute /\ preview=NoRoute /\ interrupt=NoRoute /\ outbox={} /\ Next /\ event'="Close"
  /\ UNCHANGED <<listener,peers,retired,scope,request,pending,preview,outbox,expected,delivered,interrupt,stopTarget>>
ListenerJoin ==
  /\ state="Closing" /\ listener /\ listener'=FALSE
  /\ UNCHANGED <<state,event,peers,retired,scope,request,pending,preview,outbox,expected,delivered,interrupt,stopTarget>>
Joined ==
  /\ ~listener /\ peers={} /\ pending=NoRoute /\ preview=NoRoute /\ interrupt=NoRoute /\ outbox={} /\ Next /\ event'="Joined"
  /\ UNCHANGED <<listener,peers,retired,scope,request,pending,preview,outbox,expected,delivered,interrupt,stopTarget>>
SafetyNext == Start \/ Notify \/ Accept \/ Resume \/ Admit \/ Preview \/ PreviewJoin \/ PreviewFail \/
              InterruptAdmit \/ InterruptAck \/ InterruptDrop \/ Enqueue \/ Deliver \/ Drop \/ RefuseAdmission \/ PeerJoin \/ Fail \/ Close \/ ListenerJoin \/ Joined
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
Bounded == Cardinality(peers)<=Capacity
ReadingHasRoom == state="Reading" => Cardinality(peers)<Capacity
ScopeNeverReused == /\ peers \cap retired={} /\ peers \cup retired=1..scope
ExactDelivery == delivered=expected
PinnedRoute == /\ (pending=NoRoute \/ (pending.scope \in (peers \cup retired) /\ pending.request \in 1..request))
               /\ \A r \in outbox: r.scope \in peers /\ r.request<=request
PreviewBound == preview=NoRoute \/ (preview=pending /\ preview.scope \in peers /\ ~HasBatch(preview.scope))
InterruptBound == interrupt=NoRoute \/
  (pending#NoRoute /\ interrupt.scope \in peers /\ interrupt#pending
   /\ interrupt.request=request /\ interrupt.request>pending.request /\ ~HasBatch(interrupt.scope))
StopPinned == stopTarget=NoRoute \/ stopTarget=pending
NoOverlappingPeerOutput ==
  /\ (\A r \in outbox: r.scope=pending.scope => r.request>pending.request)
  /\ \A p \in peers: Cardinality({r \in outbox:r.scope=p})<=1
ClosedPhysically == state="Closed" => ~listener /\ peers={} /\ pending=NoRoute /\ preview=NoRoute /\ interrupt=NoRoute /\ outbox={}
====
