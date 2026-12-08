---- MODULE LocalHumanSocketSafety ----
EXTENDS DialogueIngressPhase, Naturals, FiniteSets
\* Reuses the generated ingress topology for the listening handle.
\* Abstracts physically joined peer handles, bounded slots and one exact
\* accepted reply route. Socket framing and OS error paths are runtime tests.
Capacity == 2
ScopeLimit == 3
RequestLimit == 3
NoRoute == [scope |-> 0, request |-> 0]
VARIABLES listener, peers, retired, scope, request, pending, expected, delivered
vars == <<state,event,listener,peers,retired,scope,request,pending,expected,delivered>>
SafetyInit ==
  /\ Init /\ listener=FALSE /\ peers={} /\ retired={}
  /\ scope=0 /\ request=0 /\ pending=NoRoute
  /\ expected=NoRoute /\ delivered=NoRoute
Start ==
  /\ Next /\ event'="Start" /\ listener'=TRUE
  /\ UNCHANGED <<peers,retired,scope,request,pending,expected,delivered>>
Notify ==
  /\ listener /\ Next /\ event'="Pause"
  /\ UNCHANGED <<listener,peers,retired,scope,request,pending,expected,delivered>>
Accept ==
  /\ state="Paused" /\ pending=NoRoute
  /\ Cardinality(peers)<Capacity /\ scope<ScopeLimit
  /\ scope'=scope+1 /\ peers'=peers \cup {scope'}
  /\ UNCHANGED <<state,event,listener,retired,request,pending,expected,delivered>>
Resume ==
  /\ Cardinality(peers)<Capacity /\ Next /\ event'="Resume"
  /\ UNCHANGED <<listener,peers,retired,scope,request,pending,expected,delivered>>
Admit ==
  /\ state \in {"Reading","Paused"} /\ pending=NoRoute /\ request<RequestLimit
  /\ \E p \in peers:
      /\ request'=request+1 /\ pending'=[scope |-> p, request |-> request']
  /\ UNCHANGED <<state,event,listener,peers,retired,scope,expected,delivered>>
Deliver ==
  /\ pending#NoRoute /\ pending.scope \in peers
  /\ expected'=pending /\ delivered'=pending /\ pending'=NoRoute
  /\ UNCHANGED <<state,event,listener,peers,retired,scope,request>>
Drop ==
  /\ pending#NoRoute /\ pending.scope \in peers
  /\ peers'=peers \ {pending.scope} /\ retired'=retired \cup {pending.scope}
  /\ pending'=NoRoute
  /\ UNCHANGED <<state,event,listener,scope,request,expected,delivered>>
PeerJoin ==
  /\ pending=NoRoute /\ state \in {"Reading","Paused","Failed","Closing"}
  /\ \E p \in peers:
      /\ peers'=peers \ {p} /\ retired'=retired \cup {p}
  /\ UNCHANGED <<state,event,listener,scope,request,pending,expected,delivered>>
Fail ==
  /\ Next /\ event'="Fail"
  /\ UNCHANGED <<listener,peers,retired,scope,request,pending,expected,delivered>>
Close ==
  /\ pending=NoRoute /\ Next /\ event'="Close"
  /\ UNCHANGED <<listener,peers,retired,scope,request,pending,expected,delivered>>
ListenerJoin ==
  /\ state="Closing" /\ listener /\ listener'=FALSE
  /\ UNCHANGED <<state,event,peers,retired,scope,request,pending,expected,delivered>>
Joined ==
  /\ ~listener /\ peers={} /\ pending=NoRoute /\ Next /\ event'="Joined"
  /\ UNCHANGED <<listener,peers,retired,scope,request,pending,expected,delivered>>
SafetyNext == Start \/ Notify \/ Accept \/ Resume \/ Admit \/ Deliver \/ Drop \/
              PeerJoin \/ Fail \/ Close \/ ListenerJoin \/ Joined
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
Bounded == Cardinality(peers)<=Capacity
ReadingHasRoom == state="Reading" => Cardinality(peers)<Capacity
ScopeNeverReused == /\ peers \cap retired={} /\ peers \cup retired=1..scope
ExactDelivery == delivered=expected
PinnedRoute == pending=NoRoute \/ (pending.scope \in peers /\ pending.request=request)
ClosedPhysically == state="Closed" => ~listener /\ peers={} /\ pending=NoRoute
====
