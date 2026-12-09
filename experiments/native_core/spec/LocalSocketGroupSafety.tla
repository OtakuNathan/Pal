---- MODULE LocalSocketGroupSafety ----
EXTENDS LocalResidentTextPhase, Naturals
\* Two human physical adapters and one passive discard provider, on one common
\* lifecycle. The passive provider participates in mount/retirement,
\* but cannot manufacture a human input or reply route.
Endpoints == 0..2
HumanEndpoints == 0..1
Routes == HumanEndpoints \X (1..2) \X (1..2)
NoRoute == <<3,0,0>>
Scope(r) == r[1]*4+r[2]
VARIABLES attempted, mounted, joined, debt, main, immediate, delivered, expected, last, success, sourceSlot, plain, matched
vars == <<state,event,attempted,mounted,joined,debt,main,immediate,delivered,expected,last,success,sourceSlot,plain,matched>>
GroupInit ==
  /\ Init /\ attempted={} /\ mounted={} /\ joined={} /\ debt={}
  /\ main=NoRoute /\ immediate=NoRoute /\ delivered=NoRoute /\ expected=NoRoute
  /\ last="init" /\ success=FALSE /\ sourceSlot=3 /\ plain=FALSE /\ matched=FALSE
Mount ==
  /\ state="Fresh" /\ attempted=mounted /\ attempted # Endpoints
  /\ \E e \in Endpoints \ attempted:
       /\ attempted'=attempted \cup {e}
       /\ mounted' \in {mounted, mounted \cup {e}}
  /\ last'="mount"
  /\ UNCHANGED <<state,event,joined,debt,main,immediate,delivered,expected,success>>
Start ==
  /\ mounted=Endpoints /\ Next /\ event'="Start"
  /\ last'="start"
  /\ UNCHANGED <<attempted,mounted,joined,debt,main,immediate,delivered,expected,success>>
Admit ==
  /\ state="Serving" /\ mounted=Endpoints /\ main=NoRoute /\ immediate=NoRoute
  /\ main' \in Routes /\ last'="admit"
  /\ sourceSlot' \in Endpoints /\ main'[1]=sourceSlot' /\ UNCHANGED <<plain,matched>>
  /\ UNCHANGED <<state,event,attempted,mounted,joined,debt,immediate,delivered,expected,success>>
Immediate ==
  /\ state="Serving" /\ main#NoRoute /\ immediate=NoRoute
  /\ immediate' \in Routes /\ Scope(immediate')#Scope(main)
  /\ last'="immediate"
  /\ sourceSlot' \in Endpoints /\ immediate'[1]=sourceSlot'
  /\ plain' \in BOOLEAN /\ matched' \in BOOLEAN /\ plain' /\ matched'
  /\ UNCHANGED <<state,event,attempted,mounted,joined,debt,main,delivered,expected,success>>
Deliver ==
  /\ state \in {"Serving","Draining"}
  /\ ( ( /\ main#NoRoute /\ expected'=main /\ delivered'=expected'
          /\ main'=NoRoute /\ UNCHANGED immediate )
       \/ ( /\ immediate#NoRoute /\ expected'=immediate /\ delivered'=expected'
             /\ immediate'=NoRoute /\ UNCHANGED main ) )
  /\ last'="deliver"
  /\ UNCHANGED <<state,event,attempted,mounted,joined,debt,success>>
Refuse ==
  /\ main#NoRoute /\ delivered' \in Routes /\ delivered'#main
  /\ expected'=main /\ last'="refuse"
  /\ UNCHANGED <<state,event,attempted,mounted,joined,debt,main,immediate,success>>
Stop ==
  /\ Next /\ event'="Stop" /\ last'="stop"
  /\ UNCHANGED <<attempted,mounted,joined,debt,main,immediate,delivered,expected,success>>
Close ==
  /\ main=NoRoute /\ immediate=NoRoute /\ Next /\ event'="Close"
  /\ last'="close"
  /\ UNCHANGED <<attempted,mounted,joined,debt,main,immediate,delivered,expected,success>>
JoinSlot ==
  /\ state="Closing"
  /\ \E e \in attempted \ joined:
       /\ joined'=joined \cup {e}
       /\ debt' \in {debt, debt \cup {e}}
  /\ last'="slot"
  /\ UNCHANGED <<state,event,attempted,mounted,main,immediate,delivered,expected,success>>
JoinGroup ==
  /\ joined=attempted /\ Next /\ event'="Joined"
  /\ success'=(debt={}) /\ last'="joined"
  /\ UNCHANGED <<attempted,mounted,joined,debt,main,immediate,delivered,expected>>
GroupNext == Admit \/ Immediate \/ ((Mount \/ Start \/ Deliver \/ Refuse \/ Stop \/ Close \/ JoinSlot \/ JoinGroup) /\ UNCHANGED <<sourceSlot,plain,matched>>)
GroupSpec == GroupInit /\ [][GroupNext]_vars
AllMountsBeforeServing == state="Serving" => mounted=Endpoints
NoSamePeerImmediate == immediate#NoRoute /\ main#NoRoute => Scope(immediate)#Scope(main)
ExactDelivery == last="deliver" => delivered=expected
JoinedAll == state="Closed" => joined=attempted
SuccessWithoutDebt == success => state="Closed" /\ debt={}
NoUnjoinedRelease == joined \subseteq attempted /\ debt \subseteq joined
NoPendingAfterClose == state \in {"Closing","Closed"} => main=NoRoute /\ immediate=NoRoute
HumanRoutesOnly == (main=NoRoute \/ main \in Routes) /\ (immediate=NoRoute \/ immediate \in Routes)
ExactIngressSlot == (last="admit" => main[1]=sourceSlot) /\ (last="immediate" => immediate[1]=sourceSlot)
NativeControlClass == last="immediate" => plain /\ matched
NamespaceDisjoint == state="Serving" => \A a,b \in Routes: a[1]#b[1] => Scope(a)#Scope(b)
====
