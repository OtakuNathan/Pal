---- MODULE MemorySwapColdTargetRestoration ----
EXTENDS Naturals
\* Payload custody over the existing cold catalogue and generated
\* background phases. A durable unpaused job may authorize exactly
\* one declared inactive target, not the rest of the language roster.
VARIABLES declared,paused,other,routeFree,scopeCurrent,row,token,selected,loaded,mounted,proofExact,phase,last
vars == <<declared,paused,other,routeFree,scopeCurrent,row,token,selected,loaded,mounted,proofExact,phase,last>>
Eligible == declared /\ ~paused /\ ~other /\ routeFree /\ scopeCurrent
Init == /\ declared \in BOOLEAN /\ paused \in BOOLEAN /\ other \in BOOLEAN
        /\ routeFree \in BOOLEAN /\ scopeCurrent \in BOOLEAN
        /\ row=0 /\ token=0 /\ selected=FALSE /\ loaded=FALSE /\ mounted=FALSE /\ proofExact=FALSE
        /\ phase="initial" /\ last="init"
Scan == /\ phase="initial"
        /\ selected'=Eligible /\ token'=row /\ phase'="scanned" /\ last'="scan"
        /\ UNCHANGED <<declared,paused,other,routeFree,scopeCurrent,row,loaded,mounted,proofExact>>
Load == /\ phase="scanned" /\ selected
        /\ loaded'=TRUE /\ phase'="loading" /\ last'="load"
        /\ UNCHANGED <<declared,paused,other,routeFree,scopeCurrent,row,token,selected,mounted,proofExact>>
Observe == /\ phase="loading"
           /\ proofExact' \in BOOLEAN
           /\ mounted'=proofExact' /\ phase'="observed" /\ last'="observe"
           /\ UNCHANGED <<declared,paused,other,routeFree,scopeCurrent,row,token,selected,loaded>>
ChangeRoute == /\ phase#"launched" /\ routeFree'=~routeFree /\ last'="route"
               /\ UNCHANGED <<declared,paused,other,scopeCurrent,row,token,selected,loaded,mounted,proofExact,phase>>
ChangeJob == /\ phase#"launched" /\ row=0 /\ row'=1 /\ paused' \in BOOLEAN /\ last'="row"
             /\ UNCHANGED <<declared,other,routeFree,scopeCurrent,token,selected,loaded,mounted,proofExact,phase>>
ChangeScope == /\ phase#"launched" /\ scopeCurrent'=~scopeCurrent /\ last'="scope"
               /\ UNCHANGED <<declared,paused,other,routeFree,row,token,selected,loaded,mounted,proofExact,phase>>
Launch == /\ phase="observed" /\ mounted /\ row=token /\ ~paused /\ scopeCurrent /\ routeFree
          /\ phase'="launched" /\ last'="launch"
          /\ UNCHANGED <<declared,paused,other,routeFree,scopeCurrent,row,token,selected,loaded,mounted,proofExact>>
Next == Scan \/ Load \/ Observe \/ ChangeRoute \/ ChangeJob \/ ChangeScope \/ Launch
RestorationSpec == Init /\ [][Next]_vars
ExactSelection == last="scan" /\ selected => Eligible
OnlySelectedLoad == loaded => selected /\ declared
ExactMount == mounted => proofExact /\ loaded
ExactLaunch == phase="launched" => selected /\ mounted /\ row=token /\ ~paused /\ scopeCurrent /\ routeFree
====
