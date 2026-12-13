---- MODULE MemorySwapSleepNotice ----
EXTENDS Naturals
VARIABLES route, observed, receipt, operator, held, pending, frozen, freezeRoute, freezeObserved, freezeReceipt
vars == <<route, observed, receipt, operator, held, pending, frozen, freezeRoute, freezeObserved, freezeReceipt>>
Routes == {0,1,2,3} \* absent, local socket, two distinguishable external routes
Init == /\ route \in Routes /\ observed=0 /\ receipt=FALSE /\ operator \in BOOLEAN
        /\ held=FALSE /\ pending=FALSE /\ frozen=FALSE
        /\ freezeRoute=0 /\ freezeObserved=0 /\ freezeReceipt=FALSE
Claim == /\ ~held /\ ~frozen /\ held'=TRUE /\ observed'=route
         /\ UNCHANGED <<route,receipt,operator,pending,frozen,freezeRoute,freezeObserved,freezeReceipt>>
Submit == /\ held /\ operator /\ observed>1 /\ ~pending /\ ~receipt /\ ~frozen
          /\ pending'=TRUE
          /\ UNCHANGED <<route,observed,receipt,operator,held,frozen,freezeRoute,freezeObserved,freezeReceipt>>
Join == /\ held /\ pending /\ pending'=FALSE /\ receipt' \in BOOLEAN
        /\ UNCHANGED <<route,observed,operator,held,frozen,freezeRoute,freezeObserved,freezeReceipt>>
Change == /\ route' \in Routes
          /\ UNCHANGED <<observed,receipt,operator,held,pending,frozen,freezeRoute,freezeObserved,freezeReceipt>>
Freeze == /\ held /\ ~pending /\ ~frozen
          /\ ((route=0 /\ observed=0) \/ (operator /\ observed<=1 /\ route<=1) \/
               (operator /\ observed>1 /\ receipt /\ route=observed))
          /\ frozen'=TRUE /\ freezeRoute'=route /\ freezeObserved'=observed /\ freezeReceipt'=receipt
          /\ UNCHANGED <<route,observed,receipt,operator,held,pending>>
Release == /\ held /\ ~pending /\ held'=FALSE /\ receipt'=FALSE
           /\ UNCHANGED <<route,observed,operator,pending,frozen,freezeRoute,freezeObserved,freezeReceipt>>
Next == Claim \/ Submit \/ Join \/ Change \/ Freeze \/ Release
SleepSpec == Init /\ [][Next]_vars
ExactExternal == ~(frozen /\ freezeRoute>1) \/ (operator /\ freezeObserved=freezeRoute /\ freezeReceipt)
NoPendingRelease == pending => held
ColdNoticeFree == ~(frozen /\ ~operator) \/ freezeRoute=0
====
