---- MODULE MemorySwapGenerationBackgroundCustody ----
VARIABLES state,event,prepared,notified,hold,work,stop,pause,published,mounted,released,indexed,badStart
phase == INSTANCE MemorySwapGenerationBackgroundPhase
vars == <<state,event,prepared,notified,hold,work,stop,pause,published,mounted,released,indexed,badStart>>
Init == /\ phase!Init /\ prepared=FALSE /\ notified=FALSE /\ hold=FALSE /\ work=FALSE
        /\ stop=FALSE /\ pause=FALSE /\ published=FALSE /\ mounted=FALSE /\ released=FALSE /\ indexed=FALSE /\ badStart=FALSE
Begin == /\ state="Idle" /\ ~stop /\ phase!Next /\ event'="Begin"
         /\ prepared'=FALSE /\ notified'=FALSE /\ published'=FALSE /\ mounted'=FALSE /\ released'=FALSE /\ indexed'=FALSE /\ badStart'=FALSE /\ pause'=FALSE
         /\ UNCHANGED <<hold,work,stop>>
Copy == /\ state="Copying" /\ phase!Next /\ event'="Copied" /\ prepared'=TRUE
        /\ UNCHANGED <<notified,hold,work,stop,pause,published,mounted,released,indexed,badStart>>
Notice == /\ state="Notice" /\ phase!Next /\ event'="Notified" /\ notified'=TRUE
          /\ UNCHANGED <<prepared,hold,work,stop,pause,published,mounted,released,indexed,badStart>>
Claim == /\ state="Waiting" /\ phase!Next /\ event'="Claim"
         /\ UNCHANGED <<prepared,notified,hold,work,stop,pause,published,mounted,released,indexed,badStart>>
Retry == /\ state="Claiming" /\ phase!Next /\ event'="Retry"
         /\ UNCHANGED <<prepared,notified,hold,work,stop,pause,published,mounted,released,indexed,badStart>>
Finalize == /\ state="Claiming" /\ ~stop /\ ~pause /\ notified /\ prepared
            /\ phase!Next /\ event'="Claimed"
            /\ work'=TRUE /\ hold'=TRUE /\ prepared'=FALSE /\ badStart'=(stop \/ pause)
            /\ UNCHANGED <<notified,stop,pause,published,mounted,released,indexed>>
SkipClaim == /\ state="Claiming" /\ (stop \/ pause) /\ phase!Next /\ event'="Join"
             /\ hold'=TRUE /\ prepared'=FALSE
             /\ UNCHANGED <<notified,work,stop,pause,published,mounted,released,indexed,badStart>>
Join == /\ state="Finalizing" /\ phase!Next /\ event'="Join"
        /\ work'=FALSE /\ published' \in BOOLEAN /\ mounted' \in BOOLEAN /\ (mounted' => published')
        /\ UNCHANGED <<prepared,notified,hold,stop,pause,released,indexed,badStart>>
Release == /\ state="Releasing" /\ phase!Next /\ event'=(IF pause THEN "Pause" ELSE "Done")
           /\ hold'=FALSE /\ released'=TRUE /\ indexed'=(published /\ mounted /\ ~stop /\ ~pause)
           /\ UNCHANGED <<prepared,notified,work,stop,pause,published,mounted,badStart>>
Pause == /\ state \in {"Notice","Waiting"} /\ pause /\ phase!Next /\ event'="Pause"
         /\ prepared'=FALSE
         /\ UNCHANGED <<notified,hold,work,stop,pause,published,mounted,released,indexed,badStart>>
Done == /\ state \in {"Copying","Notice","Waiting","Pausing"} /\ phase!Next /\ event'="Done"
        /\ prepared'=FALSE
        /\ UNCHANGED <<notified,hold,work,stop,pause,published,mounted,released,indexed,badStart>>
Request == /\ state#"Idle" /\ stop' \in BOOLEAN /\ pause' \in BOOLEAN /\ (stop => stop') /\ (pause => pause')
           /\ UNCHANGED <<state,event,prepared,notified,hold,work,published,mounted,released,indexed,badStart>>
Next == Begin \/ Copy \/ Notice \/ Claim \/ Retry \/ Finalize \/ SkipClaim \/ Join \/ Release \/ Pause \/ Done \/ Request
CustodySpec == Init /\ [][Next]_vars
FinalCustody == ~work \/ (hold /\ notified /\ ~prepared)
PauseCustody == state#"Pausing" \/ (~hold /\ ~work)
IdleCustody == state#"Idle" \/ (~hold /\ ~work /\ ~prepared)
IndexCustody == ~indexed \/ (published /\ mounted /\ released)
NoFinalizeAfterStop == ~badStart
====
