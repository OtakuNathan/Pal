---- MODULE LocalHumanSocketSafety ----
EXTENDS DialogueIngressPhase, Naturals, FiniteSets
\* Reuses the generated ingress topology for the listening handle.
\* The single admitted human operation joins into a peer outbox, which
\* can complete independently of another peer's admitted operation.
Capacity == 2
ScopeLimit == 3
RequestLimit == 3
NoRoute == [scope |-> 0, request |-> 0]
VARIABLES listener, peers, retired, scope, request, pending, outbox, expected, delivered
vars == <<state,event,listener,peers,retired,scope,request,pending,outbox,expected,delivered>>
HasBatch(p) == \E r \in outbox: r.scope=p
SafetyInit ==
  /\ Init /\ listener=FALSE /\ peers={} /\ retired={}
  /\ scope=0 /\ request=0 /\ pending=NoRoute /\ outbox={}
  /\ expected=NoRoute /\ delivered=NoRoute
Start ==
  /\ Next /\ event'="Start" /\ listener'=TRUE
  /\ UNCHANGED <<peers,retired,scope,request,pending,outbox,expected,delivered>>
Notify ==
  /\ listener /\ Next /\ event'="Pause"
  /\ UNCHANGED <<listener,peers,retired,scope,request,pending,outbox,expected,delivered>>
Accept ==
  /\ state="Paused" /\ pending=NoRoute
  /\ Cardinality(peers)<Capacity /\ scope<ScopeLimit
  /\ scope'=scope+1 /\ peers'=peers \cup {scope'}
  /\ UNCHANGED <<state,event,listener,retired,request,pending,outbox,expected,delivered>>
Resume ==
  /\ Cardinality(peers)<Capacity /\ Next /\ event'="Resume"
  /\ UNCHANGED <<listener,peers,retired,scope,request,pending,outbox,expected,delivered>>
Admit ==
  /\ state \in {"Reading","Paused"} /\ pending=NoRoute /\ request<RequestLimit
  /\ \E p \in peers:
      /\ ~HasBatch(p)
      /\ request'=request+1 /\ pending'=[scope |-> p, request |-> request']
  /\ UNCHANGED <<state,event,listener,peers,retired,scope,outbox,expected,delivered>>
Enqueue ==
  /\ pending#NoRoute /\ pending.scope \in peers
  /\ outbox'=outbox \cup {pending} /\ pending'=NoRoute
  /\ UNCHANGED <<state,event,listener,peers,retired,scope,request,expected,delivered>>
Deliver ==
  /\ \E r \in outbox:
      /\ expected'=r /\ delivered'=r /\ outbox'=outbox \ {r}
  /\ UNCHANGED <<state,event,listener,peers,retired,scope,request,pending>>
Drop ==
  /\ \E r \in outbox:
      /\ peers'=peers \ {r.scope} /\ retired'=retired \cup {r.scope}
      /\ outbox'=outbox \ {r}
  /\ UNCHANGED <<state,event,listener,scope,request,pending,expected,delivered>>
RefuseAdmission ==
  /\ pending#NoRoute /\ pending.scope \in peers
  /\ peers'=peers \ {pending.scope} /\ retired'=retired \cup {pending.scope}
  /\ pending'=NoRoute
  /\ UNCHANGED <<state,event,listener,scope,request,outbox,expected,delivered>>
PeerJoin ==
  /\ pending=NoRoute /\ state \in {"Reading","Paused","Failed","Closing"}
  /\ \E p \in peers:
      /\ ~HasBatch(p)
      /\ peers'=peers \ {p} /\ retired'=retired \cup {p}
  /\ UNCHANGED <<state,event,listener,scope,request,pending,outbox,expected,delivered>>
Fail ==
  /\ Next /\ event'="Fail"
  /\ UNCHANGED <<listener,peers,retired,scope,request,pending,outbox,expected,delivered>>
Close ==
  /\ pending=NoRoute /\ outbox={} /\ Next /\ event'="Close"
  /\ UNCHANGED <<listener,peers,retired,scope,request,pending,outbox,expected,delivered>>
ListenerJoin ==
  /\ state="Closing" /\ listener /\ listener'=FALSE
  /\ UNCHANGED <<state,event,peers,retired,scope,request,pending,outbox,expected,delivered>>
Joined ==
  /\ ~listener /\ peers={} /\ pending=NoRoute /\ outbox={} /\ Next /\ event'="Joined"
  /\ UNCHANGED <<listener,peers,retired,scope,request,pending,outbox,expected,delivered>>
SafetyNext == Start \/ Notify \/ Accept \/ Resume \/ Admit \/ Enqueue \/ Deliver \/ Drop \/
              RefuseAdmission \/ PeerJoin \/ Fail \/ Close \/ ListenerJoin \/ Joined
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
Bounded == Cardinality(peers)<=Capacity
ReadingHasRoom == state="Reading" => Cardinality(peers)<Capacity
ScopeNeverReused == /\ peers \cap retired={} /\ peers \cup retired=1..scope
ExactDelivery == delivered=expected
PinnedRoute == /\ (pending=NoRoute \/ (pending.scope \in peers /\ pending.request=request))
               /\ \A r \in outbox: r.scope \in peers /\ r.request<=request
NoOverlappingPeerOutput ==
  /\ (pending=NoRoute \/ ~HasBatch(pending.scope))
  /\ \A p \in peers: Cardinality({r \in outbox:r.scope=p})<=1
ClosedPhysically == state="Closed" => ~listener /\ peers={} /\ pending=NoRoute /\ outbox={}
====
