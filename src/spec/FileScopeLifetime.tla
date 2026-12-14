---- MODULE FileScopeLifetime ----
EXTENDS ExecutionGatePhase, Naturals
CONSTANTS Unsafe, UnsafeReceipt
VARIABLES pins, releases, bodies, stopped, joined, poisoned, failedReceipt
vars == <<state,event,pins,releases,bodies,stopped,joined,poisoned,failedReceipt>>
ScopeInit == Init /\ pins=0 /\ releases=0 /\ bodies=0 /\ stopped=FALSE /\ joined=FALSE
             /\ poisoned=FALSE /\ failedReceipt=FALSE
Admit == /\ ~stopped /\ pins<2 /\ pins'=pins+1 /\ releases'=releases+1
         /\ UNCHANGED <<state,event,bodies,stopped,joined,poisoned,failedReceipt>>
Grant == /\ ~stopped /\ ~poisoned /\ Next /\ event'="Writer" /\ pins>0 /\ releases>0 /\ bodies'=1
         /\ UNCHANGED <<pins,releases,stopped,joined,poisoned,failedReceipt>>
Return == /\ Next /\ event'="ReleaseWriter" /\ bodies=1 /\ bodies'=0
          /\ UNCHANGED <<pins,releases,stopped,joined,poisoned,failedReceipt>>
Consume == /\ pins>0 /\ releases>0 /\ (Unsafe \/ bodies=0 \/ pins>1)
           /\ pins'=pins-1 /\ releases'=releases-1
           /\ UNCHANGED <<state,event,bodies,stopped,joined,poisoned,failedReceipt>>
Stop == /\ ~stopped /\ stopped'=TRUE
        /\ UNCHANGED <<state,event,pins,releases,bodies,joined,poisoned,failedReceipt>>
Join == /\ stopped /\ pins=0 /\ ~joined /\ joined'=TRUE
        /\ UNCHANGED <<state,event,pins,releases,bodies,stopped,poisoned,failedReceipt>>
(* Accepted node failure must poison before its receipt can leave the owner. *)
Failure == /\ pins>0 /\ ~failedReceipt /\ failedReceipt'=TRUE /\ poisoned'=~UnsafeReceipt
           /\ UNCHANGED <<state,event,pins,releases,bodies,stopped,joined>>
ScopeSpec == ScopeInit /\ [][Admit \/ Grant \/ Return \/ Consume \/ Stop \/ Join \/ Failure]_vars
CallerPin == bodies=1 => pins>0 /\ releases>0
PhysicalJoin == joined => bodies=0 /\ pins=0 /\ releases=0
ReleaseReserved == releases=pins
ErrorAfterPoison == failedReceipt => poisoned
====
