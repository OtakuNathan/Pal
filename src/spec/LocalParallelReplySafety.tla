---- MODULE LocalParallelReplySafety ----
EXTENDS Naturals, FiniteSets
\* Adapter-level route and watch credit. The generated per-peer outbox,
\* listener, ordinary and side operation phases are checked separately.
\* Watches can detach/rearm without consuming a model receipt.
Roles == {"main","side","control"}
Models == {"main","side"}
Peers == 1..3
Limit == 4
NoRoute == <<0,0>>
Routes == Peers \X (1..Limit)
VARIABLES route, watch, ready, live, batches, seq, delivered, expected,
          stopTarget, expectedStop, last, priorSide
vars == <<route,watch,ready,live,batches,seq,delivered,expected,
          stopTarget,expectedStop,last,priorSide>>
Active == {route[r]:r \in Roles} \ {NoRoute}
HasBatch(p) == \E r \in batches: r[1]=p
Free(p) == p \in live /\ ~HasBatch(p) /\ \A r \in Active: r[1]#p
Init ==
  /\ route=[r \in Roles |-> NoRoute] /\ watch=[r \in Models |-> NoRoute]
  /\ ready={} /\ live=Peers /\ batches={} /\ seq=0
  /\ delivered=NoRoute /\ expected=NoRoute
  /\ stopTarget=NoRoute /\ expectedStop=NoRoute /\ last="init" /\ priorSide=NoRoute
MainAdmit ==
  /\ route["main"]=NoRoute /\ route["side"]=NoRoute /\ route["control"]=NoRoute /\ seq<Limit
  /\ \E p \in Peers:
      /\ Free(p) /\ seq'=seq+1
      /\ route'=[route EXCEPT !["main"] = <<p,seq'>>]
  /\ last'="main-admit"
  /\ UNCHANGED <<watch,ready,live,batches,delivered,expected,stopTarget,expectedStop>>
SideAdmit ==
  /\ route["main"]#NoRoute /\ route["side"]=NoRoute /\ seq<Limit
  /\ \E p \in Peers:
      /\ Free(p) /\ seq'=seq+1
      /\ route'=[route EXCEPT !["side"] = <<p,seq'>>]
  /\ last'="side-admit"
  /\ UNCHANGED <<watch,ready,live,batches,delivered,expected,stopTarget,expectedStop>>
ControlAdmit ==
  /\ (route["main"]#NoRoute \/ route["side"]#NoRoute) /\ route["control"]=NoRoute /\ seq<Limit
  /\ \E p \in Peers:
      /\ Free(p) /\ seq'=seq+1
      /\ route'=[route EXCEPT !["control"] = <<p,seq'>>]
  /\ last'="control-admit"
  /\ UNCHANGED <<watch,ready,live,batches,delivered,expected,stopTarget,expectedStop>>
Arm ==
  /\ \E r \in Models:
      /\ route[r]#NoRoute /\ r \notin ready /\ watch[r]=NoRoute
      /\ watch'=[watch EXCEPT ![r]=route[r]]
  /\ last'="arm"
  /\ UNCHANGED <<route,ready,live,batches,seq,delivered,expected,stopTarget,expectedStop>>
Take ==
  /\ \E r \in Models:
      /\ watch[r]#NoRoute /\ watch[r]=route[r]
      /\ watch'=[watch EXCEPT ![r]=NoRoute]
      /\ ready' \in {ready,ready \cup {r}}
  /\ last'="take"
  /\ UNCHANGED <<route,live,batches,seq,delivered,expected,stopTarget,expectedStop>>
Detach ==
  /\ route["main"]=NoRoute \/ "main" \in ready
  /\ watch["side"]#NoRoute
  /\ watch'=[watch EXCEPT !["side"]=NoRoute]
  /\ last'="detach"
  /\ UNCHANGED <<route,ready,live,batches,seq,delivered,expected,stopTarget,expectedStop>>
ModelPublish ==
  /\ \E r \in Models:
      /\ r \in ready /\ route[r]#NoRoute /\ watch[r]=NoRoute
      /\ expected'=route[r] /\ delivered'=route[r]
      /\ batches'=IF route[r][1] \in live THEN batches \cup {route[r]} ELSE batches
      /\ route'=[route EXCEPT ![r]=NoRoute]
      /\ ready'=ready \ {r}
  /\ last'="model-publish"
  /\ UNCHANGED <<watch,live,seq,stopTarget,expectedStop>>
ControlPublish ==
  /\ route["control"]#NoRoute
  /\ expected'=route["control"] /\ delivered'=route["control"]
  /\ batches'=IF route["control"][1] \in live THEN batches \cup {route["control"]} ELSE batches
  /\ route'=[route EXCEPT !["control"]=NoRoute]
  /\ expectedStop'=IF route["main"]#NoRoute THEN route["main"] ELSE route["side"]
  /\ stopTarget' \in {NoRoute,expectedStop'}
  /\ last'="control-publish"
  /\ UNCHANGED <<watch,ready,live,seq>>
Deliver ==
  /\ \E r \in batches: batches'=batches \ {r}
  /\ last'="deliver"
  /\ UNCHANGED <<route,watch,ready,live,seq,delivered,expected,stopTarget,expectedStop>>
PeerRetire ==
  /\ \E p \in live:
      /\ live'=live \ {p}
      /\ batches'={r \in batches:r[1]#p}
  /\ last'="retire"
  /\ UNCHANGED <<route,watch,ready,seq,delivered,expected,stopTarget,expectedStop>>
Next ==
  /\ (MainAdmit \/ SideAdmit \/ ControlAdmit \/ Arm \/ Take \/ Detach \/ ModelPublish \/ ControlPublish \/ Deliver \/ PeerRetire)
  /\ priorSide'=route["side"]
Spec == Init /\ [][Next]_vars
TypeOK == /\ route \in [Roles -> Routes \cup {NoRoute}]
          /\ watch \in [Models -> Routes \cup {NoRoute}]
          /\ ready \subseteq Models /\ live \subseteq Peers /\ batches \subseteq Routes
ExactCredits == \A r,s \in Roles: (r#s /\ route[r]#NoRoute /\ route[s]#NoRoute) => route[r][1]#route[s][1]
ExactOutput == delivered=expected
IndependentWatch == \A r \in Models: watch[r]#NoRoute => watch[r]=route[r]
DetachPreservesCredit == last="detach" => route["side"]=priorSide
NoOrdinaryOvertake == last="main-admit" => priorSide=NoRoute
ExactInterrupt == stopTarget=NoRoute \/ stopTarget=expectedStop
PerPeerOutbox == /\ \A r \in Active: ~HasBatch(r[1])
                /\ \A p \in Peers: Cardinality({r \in batches:r[1]=p})<=1
====
