---- MODULE MemorySwapColdPrepublication ----
EXTENDS Naturals, FiniteSets
\* A is an unpublished job for current source; B is a committed
\* indexing job for the same catalogue head. The actual common slot
\* never admits two distinct owners.
Jobs == {"A","B"}
VARIABLES head,row,paused,mounted,scopeCurrent,routeFree,chosen,token,stale,beforeStale,active,seen,freezeRoute,last
vars == <<head,row,paused,mounted,scopeCurrent,routeFree,chosen,token,stale,beforeStale,active,seen,freezeRoute,last>>
Eligible == {j \in Jobs: head=0 /\ scopeCurrent /\ ~paused[j] /\ (j="B" \/ (mounted /\ routeFree))}
Init == /\ head=0 /\ row=[j \in Jobs |-> 0] /\ paused=[j \in Jobs |-> j="B"]
        /\ mounted=TRUE /\ scopeCurrent=TRUE /\ routeFree=TRUE /\ chosen="none" /\ active="none"
        /\ token=[head |-> 0,row |-> 0] /\ stale=FALSE /\ beforeStale=FALSE
        /\ seen=[head |-> 0,row |-> 0,route |-> FALSE] /\ freezeRoute=FALSE /\ last="init"
Scan == /\ active="none"
        /\ LET candidates == Eligible IN
           /\ chosen'=(IF Cardinality(candidates)=1 THEN CHOOSE j \in candidates: TRUE ELSE "none")
           /\ token'=[head |-> head,row |-> IF chosen'="none" THEN 0 ELSE row[chosen']]
           /\ stale'=(IF ~scopeCurrent \/ Cardinality(candidates)>1 THEN stale ELSE TRUE)
           /\ beforeStale'=stale
           /\ last'=(IF ~scopeCurrent THEN "scope_refused" ELSE IF Cardinality(candidates)>1 THEN "ambiguous" ELSE "scan")
        /\ UNCHANGED <<head,row,paused,mounted,scopeCurrent,routeFree,active,seen,freezeRoute>>
ChangeRoute == /\ routeFree'=~routeFree /\ last'="route"
               /\ UNCHANGED <<head,row,paused,mounted,scopeCurrent,chosen,token,stale,beforeStale,active,seen,freezeRoute>>
ChangeMount == /\ mounted'=~mounted /\ last'="mount"
               /\ UNCHANGED <<head,row,paused,scopeCurrent,routeFree,chosen,token,stale,beforeStale,active,seen,freezeRoute>>
ChangeScope == /\ scopeCurrent'=~scopeCurrent /\ last'="scope"
               /\ UNCHANGED <<head,row,paused,mounted,routeFree,chosen,token,stale,beforeStale,active,seen,freezeRoute>>
ChangeHead == /\ head' \in 0..1 /\ last'="head"
              /\ UNCHANGED <<row,paused,mounted,scopeCurrent,routeFree,chosen,token,stale,beforeStale,active,seen,freezeRoute>>
ChangeRow == /\ \E j \in Jobs: /\ row[j]=0 /\ row'=[row EXCEPT ![j]=1]
                               /\ \E p \in BOOLEAN: paused'=[paused EXCEPT ![j]=p]
             /\ last'="row"
             /\ UNCHANGED <<head,mounted,scopeCurrent,routeFree,chosen,token,stale,beforeStale,active,seen,freezeRoute>>
Admit == /\ active="none" /\ chosen \in Eligible /\ head=token.head /\ row[chosen]=token.row
         /\ active'=chosen /\ seen'=[head |-> head,row |-> row[chosen],route |-> routeFree]
         /\ last'="admit"
         /\ UNCHANGED <<head,row,paused,mounted,scopeCurrent,routeFree,chosen,token,stale,beforeStale,freezeRoute>>
Freeze == /\ active="A" /\ routeFree
          /\ freezeRoute'=routeFree /\ last'="freeze"
          /\ UNCHANGED <<head,row,paused,mounted,scopeCurrent,routeFree,chosen,token,stale,beforeStale,active,seen>>
Retire == /\ active#"none" /\ active'="none" /\ last'="retire"
          /\ UNCHANGED <<head,row,paused,mounted,scopeCurrent,routeFree,chosen,token,stale,beforeStale,seen,freezeRoute>>
Next == Scan \/ ChangeRoute \/ ChangeMount \/ ChangeScope \/ ChangeHead \/ ChangeRow \/ Admit \/ Freeze \/ Retire
ColdSpec == Init /\ [][Next]_vars
SelectionEligible == last="scan" /\ chosen#"none" => chosen \in Eligible /\ Cardinality(Eligible)=1
ScopeRefusal == last="scope_refused" => chosen="none" /\ stale=beforeStale
MixedAmbiguity == last="ambiguous" => chosen="none" /\ stale=beforeStale
ExactAdmission == last="admit" => seen.head=token.head /\ seen.row=token.row
AdmissionNotice == last="admit" /\ active="A" => seen.route
FreezeNotice == last="freeze" => freezeRoute
====
