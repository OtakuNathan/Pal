---- MODULE MemorySwapGenerationBackgroundCustody ----
VARIABLES state,event,admitted,copyInFlight,prepared,notified,hold,work,stop,pause,published,mounted,released,indexed,badStart,review
phase == INSTANCE MemorySwapGenerationBackgroundPhase
vars == <<state,event,admitted,copyInFlight,prepared,notified,hold,work,stop,pause,published,mounted,released,indexed,badStart,review>>
Init == /\ review=FALSE /\ phase!Init /\ admitted=FALSE /\ copyInFlight=FALSE /\ prepared=FALSE /\ notified=FALSE /\ hold=FALSE /\ work=FALSE
        /\ stop=FALSE /\ pause=FALSE /\ published=FALSE /\ mounted=FALSE /\ released=FALSE /\ indexed=FALSE /\ badStart=FALSE
Begin == /\ state="Idle" /\ ~stop /\ phase!Next /\ event' \in {"Begin","ScheduleReview"} /\ review'=(event'="ScheduleReview")
         /\ admitted'=FALSE /\ prepared'=FALSE /\ notified'=FALSE /\ published'=FALSE /\ mounted'=FALSE /\ released'=FALSE /\ indexed'=FALSE /\ badStart'=FALSE /\ pause'=FALSE
         /\ UNCHANGED <<copyInFlight,hold,work,stop>>
Admission == /\ state="Admitting" /\ ~stop /\ phase!Next /\ event'="Admitted" /\ admitted'=TRUE
             /\ UNCHANGED <<review,copyInFlight,prepared,notified,hold,work,stop,pause,published,mounted,released,indexed,badStart>>
Notice == /\ state="Notice" /\ ~stop /\ ~pause /\ admitted /\ phase!Next /\ event'="Notified" /\ notified'=TRUE
          /\ admitted'=FALSE /\ copyInFlight'=TRUE
          /\ UNCHANGED <<review,prepared,hold,work,stop,pause,published,mounted,released,indexed,badStart>>
Copy == /\ state="Copying" /\ ~stop /\ ~pause /\ phase!Next /\ event'="Copied" /\ prepared'=TRUE /\ copyInFlight'=FALSE
        /\ UNCHANGED <<review,admitted,notified,hold,work,stop,pause,published,mounted,released,indexed,badStart>>
CopyPause == /\ state="Copying" /\ pause /\ phase!Next /\ event'="Pause" /\ copyInFlight'=FALSE
             /\ UNCHANGED <<review,admitted,prepared,notified,hold,work,stop,pause,published,mounted,released,indexed,badStart>>
Abort == /\ ~review /\ state \in {"Admitting","Notice","Copying","Waiting"} /\ phase!Next /\ event'="Abort"
         /\ admitted'=FALSE /\ copyInFlight'=FALSE /\ prepared'=FALSE
         /\ UNCHANGED <<review,notified,hold,work,stop,pause,published,mounted,released,indexed,badStart>>
Claim == /\ state="Waiting" /\ ~stop /\ ~pause /\ phase!Next /\ event'="Claim"
         /\ UNCHANGED <<review,admitted,copyInFlight,prepared,notified,hold,work,stop,pause,published,mounted,released,indexed,badStart>>
Retry == /\ state="Claiming" /\ phase!Next /\ event'="Retry"
         /\ UNCHANGED <<review,admitted,copyInFlight,prepared,notified,hold,work,stop,pause,published,mounted,released,indexed,badStart>>
Inspect == /\ state="Claiming" /\ ~stop /\ ~pause /\ notified /\ prepared
           /\ phase!Next /\ event'="Claimed" /\ hold'=TRUE
           /\ UNCHANGED <<review,admitted,copyInFlight,prepared,notified,work,stop,pause,published,mounted,released,indexed,badStart>>
DeliverNotice == /\ state="InspectingNotice" /\ ~stop /\ ~pause /\ phase!Next /\ event'="DeliverNotice"
                 /\ UNCHANGED <<review,admitted,copyInFlight,prepared,notified,hold,work,stop,pause,published,mounted,released,indexed,badStart>>
Finalize == /\ state \in {"InspectingNotice","DeliveringNotice"} /\ ~stop /\ ~pause /\ notified /\ prepared
            /\ phase!Next /\ event'="NoticeJoined"
            /\ work'=TRUE /\ prepared'=FALSE /\ badStart'=(stop \/ pause)
            /\ UNCHANGED <<notified,stop,review,pause,published,mounted,released,indexed,admitted,copyInFlight,hold>>
SkipNotice == /\ state \in {"InspectingNotice","DeliveringNotice"} /\ (stop \/ pause) /\ phase!Next /\ event'="Join"
              /\ UNCHANGED <<review,admitted,copyInFlight,prepared,notified,hold,work,stop,pause,published,mounted,released,indexed,badStart>>
SkipClaim == /\ state="Claiming" /\ (stop \/ pause) /\ phase!Next /\ event'="Join"
             /\ hold'=TRUE
             /\ UNCHANGED <<review,admitted,copyInFlight,prepared,notified,work,stop,pause,published,mounted,released,indexed,badStart>>
Join == /\ state="Finalizing" /\ phase!Next /\ event'="Join"
        /\ work'=FALSE /\ published' \in BOOLEAN /\ mounted' \in BOOLEAN /\ (mounted' => published')
        /\ UNCHANGED <<review,admitted,copyInFlight,prepared,notified,hold,stop,pause,released,indexed,badStart>>
Release == /\ state="Releasing" /\ phase!Next /\ event'=(IF pause THEN "Pause" ELSE IF prepared THEN "Abort" ELSE "Done")
           /\ hold'=FALSE /\ released'=TRUE /\ prepared'=FALSE /\ indexed'=(published /\ mounted /\ ~stop /\ ~pause)
           /\ UNCHANGED <<review,admitted,copyInFlight,notified,work,stop,pause,published,mounted,badStart>>
Pause == /\ state \in {"Notice","Waiting"} /\ pause /\ phase!Next /\ event'="Pause"
         /\ admitted'=FALSE /\ prepared'=FALSE
         /\ UNCHANGED <<review,copyInFlight,notified,hold,work,stop,pause,published,mounted,released,indexed,badStart>>
Done == /\ state \in {"Admitting","Copying","Notice","Waiting","Pausing","Aborting"} /\ phase!Next /\ event'="Done"
        /\ admitted'=FALSE /\ copyInFlight'=FALSE /\ prepared'=FALSE
        /\ UNCHANGED <<review,notified,hold,work,stop,pause,published,mounted,released,indexed,badStart>>
Request == /\ state#"Idle" /\ stop' \in BOOLEAN /\ pause' \in BOOLEAN /\ (review => ~pause') /\ (stop => stop') /\ (pause => pause')
           /\ UNCHANGED <<review,state,event,admitted,copyInFlight,prepared,notified,hold,work,published,mounted,released,indexed,badStart>>
StartReview == /\ state="Claiming" /\ review /\ ~stop /\ phase!Next /\ event'="Review" /\ hold'=TRUE
               /\ UNCHANGED <<review,admitted,copyInFlight,prepared,notified,work,stop,pause,published,mounted,released,indexed,badStart>>
SkipReview == /\ state="Reviewing" /\ phase!Next /\ event'="Join"
              /\ UNCHANGED <<review,admitted,copyInFlight,prepared,notified,hold,work,stop,pause,published,mounted,released,indexed,badStart>>
SubmitReview == /\ state="Reviewing" /\ ~stop /\ phase!Next /\ event'="Reviewed"
                /\ work'=TRUE /\ badStart'=stop
                /\ UNCHANGED <<review,admitted,copyInFlight,prepared,notified,hold,stop,pause,published,mounted,released,indexed>>
Next == StartReview \/ SkipReview \/ SubmitReview \/ Begin \/ Admission \/ Notice \/ Copy \/ CopyPause \/ Abort \/ Claim \/ Retry \/ Inspect \/ DeliverNotice \/ Finalize \/ SkipNotice \/ SkipClaim \/ Join \/ Release \/ Pause \/ Done \/ Request
CustodySpec == Init /\ [][Next]_vars
CopyCustody == ~copyInFlight \/ (state="Copying" /\ notified /\ ~admitted /\ ~hold)
FinalCustody == (~work \/ (hold /\ (notified \/ review) /\ ~prepared /\ ~copyInFlight))
                /\ (state \in {"InspectingNotice","DeliveringNotice"} => hold /\ prepared /\ ~work)
ReviewCustody == /\ (state="Reviewing" => review /\ hold /\ ~work)
                 /\ (review => ~admitted /\ ~copyInFlight /\ ~prepared /\ ~pause /\ ~notified)
                 /\ (state="Finalizing" => work)
PauseCustody == state#"Pausing" \/ (~hold /\ ~work /\ ~copyInFlight)
IdleCustody == state#"Idle" \/ (~hold /\ ~work /\ ~prepared /\ ~admitted /\ ~copyInFlight)
IndexCustody == ~indexed \/ (published /\ mounted /\ released)
NoFinalizeAfterStop == ~badStart
====
