---- MODULE MemorySwapGenerationHandoff ----
EXTENDS Naturals
VARIABLES state,event,row,token,joined,held,observed,published,bound,released,success
phase == INSTANCE MemorySwapPhase
vars == <<state,event,row,token,joined,held,observed,published,bound,released,success>>
Init == /\ state="CatchingUp" /\ event="Copied" /\ row=0 /\ token=0
        /\ joined=FALSE /\ held=FALSE /\ observed=FALSE /\ published=FALSE /\ bound=FALSE /\ released=FALSE /\ success=FALSE
Join == /\ ~joined /\ token'=row /\ joined'=TRUE
        /\ UNCHANGED <<state,event,row,held,observed,published,bound,released,success>>
ChangeRow == /\ row=0 /\ row'=1 /\ ~published
             /\ UNCHANGED <<state,event,token,joined,held,observed,published,bound,released,success>>
Fence == /\ state="CatchingUp" /\ joined /\ ~held /\ ~released /\ row=token
         /\ held'=TRUE /\ observed'=(row=token)
         /\ UNCHANGED <<state,event,row,token,joined,published,bound,released,success>>
Verify == /\ held /\ row=token /\ state="CatchingUp" /\ phase!Next /\ event'="Verified"
          /\ UNCHANGED <<row,token,joined,held,observed,published,bound,released,success>>
Publish == /\ held /\ row=token /\ state="Ready" /\ phase!Next /\ event'="Commit"
           /\ published'=TRUE
           /\ UNCHANGED <<row,token,joined,held,observed,bound,released,success>>
Bind == /\ held /\ published /\ bound'=TRUE
        /\ UNCHANGED <<state,event,row,token,joined,held,observed,published,released,success>>
Release == /\ held /\ held'=FALSE /\ released'=TRUE
           /\ success'=(published /\ bound)
           /\ UNCHANGED <<state,event,row,token,joined,observed,published,bound>>
Next == Join \/ ChangeRow \/ Fence \/ Verify \/ Publish \/ Bind \/ Release
HandoffSpec == Init /\ [][Next]_vars
JoinedBeforeFence == ~held \/ joined
ExactFenceTicket == ~held \/ observed
ExactPublication == ~published \/ row=token
SuccessJoined == ~success \/ (released /\ published /\ bound)
====
