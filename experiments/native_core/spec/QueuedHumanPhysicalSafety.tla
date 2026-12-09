---- MODULE QueuedHumanPhysicalSafety ----
EXTENDS LocalResidentTextPhase, Naturals, Sequences
\* The existing physical group owns the lifecycle. The language adapter owns
\* bounded physical ticket credits; it may not turn an enqueue into delivery.
VARIABLES route, priorRoute, pending, priorPending, nextTicket, terminal, preview, fault,
          claim, claimExtent, success, last
vars == <<state,event,route,priorRoute,pending,priorPending,nextTicket,terminal,preview,fault,claim,claimExtent,success,last>>
PhysicalInit ==
  /\ Init /\ route=0 /\ priorRoute=0 /\ pending = << >> /\ priorPending = << >>
  /\ nextTicket=1 /\ terminal=FALSE /\ preview=FALSE /\ fault=FALSE
  /\ claim=0 /\ claimExtent=0 /\ success=FALSE /\ last="init"
Start ==
  /\ Next /\ event'="Start" /\ last'="start"
  /\ UNCHANGED <<route,pending,nextTicket,terminal,preview,fault,claim,claimExtent,success>>
Admit ==
  /\ state="Serving" /\ ~fault /\ route=0 /\ Len(pending)=0
  /\ route' \in 1..2 /\ last'="admit"
  /\ UNCHANGED <<state,event,pending,nextTicket,terminal,preview,fault,claim,claimExtent,success>>
Submit ==
  /\ state \in {"Serving","Draining"} /\ ~fault /\ route#0 /\ ~terminal /\ nextTicket<=2
  /\ \E kind \in {"preview","terminal"}:
       /\ (kind="terminal" \/ ~preview)
       /\ pending'=Append(pending,[ticket |-> nextTicket, kind |-> kind, extent |-> IF kind="terminal" THEN 2 ELSE 1])
       /\ terminal'=(kind="terminal") /\ preview'=(preview \/ kind="preview")
  /\ nextTicket'=nextTicket+1 /\ last'="submit"
  /\ UNCHANGED <<state,event,route,fault,claim,claimExtent,success>>
Receipt ==
  /\ state \in {"Serving","Draining"} /\ ~fault /\ Len(pending)>0
  /\ claim' \in 1..2 /\ claimExtent' \in 0..2
  /\ claim'=Head(pending).ticket /\ claimExtent'=Head(pending).extent
  /\ pending'=Tail(pending)
  /\ IF Head(pending).kind="terminal"
        THEN /\ route'=0 /\ terminal'=FALSE /\ preview'=FALSE
        ELSE /\ preview'=FALSE /\ UNCHANGED <<route,terminal>>
  /\ last'="receipt"
  /\ UNCHANGED <<state,event,nextTicket,fault,success>>
Refuse ==
  /\ state \in {"Serving","Draining"} /\ ~fault
  /\ fault'=TRUE /\ last'="refuse"
  /\ UNCHANGED <<state,event,route,pending,nextTicket,terminal,preview,claim,claimExtent,success>>
Stop ==
  /\ Next /\ event'="Stop" /\ last'="stop"
  /\ UNCHANGED <<route,pending,nextTicket,terminal,preview,fault,claim,claimExtent,success>>
Close ==
  /\ (Len(pending)=0 \/ fault)
  /\ Next /\ event'="Close" /\ last'="close"
  /\ UNCHANGED <<route,pending,nextTicket,terminal,preview,fault,claim,claimExtent,success>>
Join ==
  /\ Next /\ event'="Joined" /\ last'="join"
  /\ success'=(Len(pending)=0 /\ ~fault)
  /\ UNCHANGED <<route,pending,nextTicket,terminal,preview,fault,claim,claimExtent>>
PhysicalNext ==
  /\ (Start \/ Admit \/ Submit \/ Receipt \/ Refuse \/ Stop \/ Close \/ Join)
  /\ priorRoute'=route /\ priorPending'=pending
PhysicalSpec == PhysicalInit /\ [][PhysicalNext]_vars
NoOvertake == last="admit" => priorRoute=0 /\ Len(priorPending)=0
ExactTicket == last="receipt" => Len(priorPending)>0 /\ claim=Head(priorPending).ticket
ExactExtent == last="receipt" => Len(priorPending)>0 /\ claimExtent=Head(priorPending).extent
RefusalKeepsDebt == last="refuse" => pending=priorPending
NoSuccessWithoutReceipt == success => state="Closed" /\ Len(pending)=0 /\ ~fault
====
