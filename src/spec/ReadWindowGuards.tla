---- MODULE ReadWindowGuards ----
EXTENDS ReadWindowPhase, Naturals, FiniteSets
CONSTANTS Width, Fault
VARIABLES arrived, good, posted, grants, stopped, barrier
vars == <<state,event,arrived,good,posted,grants,stopped,barrier>>
Slots == 1..Width
Start == /\ Init /\ arrived={} /\ good={} /\ posted={} /\ grants={}
         /\ stopped=FALSE /\ barrier=FALSE
Step(e) == Next /\ event'=e
Receive == \E i \in Slots \ arrived:
  /\ arrived'=arrived \cup {i}
  /\ good' \in {good,good \cup {i}}
  /\ IF arrived'=Slots \/ Fault="join" THEN Step("Join") ELSE Step("Receive")
  /\ UNCHANGED <<posted, grants, stopped, barrier>>
Stop == /\ Step("Stop") /\ stopped'=TRUE
        /\ UNCHANGED <<arrived,good,posted,grants,barrier>>
Claim == /\ Step("Claim") /\ UNCHANGED <<arrived,good,posted,grants,stopped,barrier>>
Post == \E i \in Slots \ posted:
  /\ (i=Cardinality(posted)+1 \/ Fault="order")
  /\ posted'=posted \cup {i}
  /\ grants'=IF i \in good \/ Fault="grant" THEN grants \cup {i} ELSE grants
  /\ IF posted'=Slots THEN Step("Finish") ELSE Step("Advance")
  /\ UNCHANGED <<arrived,good,stopped,barrier>>
Reject == /\ Step("Reject") /\ UNCHANGED <<arrived,good,posted,grants,stopped,barrier>>
Cross == /\ ~barrier /\ (state="Settled" \/ Fault="barrier")
         /\ barrier'=TRUE /\ UNCHANGED <<state,event,arrived,good,posted,grants,stopped>>
BadCancel == /\ Fault="cancel" /\ state="Draining"
             /\ state'="Discarded" /\ UNCHANGED <<event,arrived,good,posted,grants,stopped,barrier>>
Action == Receive \/ Stop \/ Claim \/ Post \/ Reject \/ Cross \/ BadCancel
WindowSpec == Start /\ [][Action]_vars
Joined == state \in {"Ready","Publishing","Settled"} => arrived=Slots
Ordered == posted=1..Cardinality(posted)
Authorized == grants \subseteq (good \cap posted)
Drained == (state="Discarded" => arrived=Slots) /\ (stopped => posted={})
BarrierSafe == barrier => (posted=Slots /\ state="Settled" /\ ~stopped)
Progress == barrier \/ state="Discarded" \/ ENABLED Action
====
