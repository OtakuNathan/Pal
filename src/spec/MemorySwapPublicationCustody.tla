---- MODULE MemorySwapPublicationCustody ----
EXTENDS Naturals
VARIABLES state,event,h,row,held,proof,lexical,ready,sealed,committed,recorded
phase == INSTANCE MemorySwapPhase
vars == <<state,event,h,row,held,proof,lexical,ready,sealed,committed,recorded>>
Init == /\ state="Ready" /\ event="Verified"
        /\ h=0 /\ row=0 /\ held=FALSE /\ proof=FALSE
        /\ lexical=FALSE /\ ready=FALSE /\ sealed=FALSE
        /\ committed=FALSE /\ recorded=FALSE
Observe == /\ state="Ready" /\ ~sealed
           /\ held' \in BOOLEAN /\ proof' \in BOOLEAN /\ lexical' \in BOOLEAN /\ ready' \in BOOLEAN
           /\ UNCHANGED <<state,event,h,row,sealed,committed,recorded>>
CatalogueChange == /\ state="Ready"
                   /\ h' \in 0..1 /\ row' \in 0..1
                   /\ UNCHANGED <<state,event,held,proof,lexical,ready,sealed,committed,recorded>>
Seal == /\ state="Ready" /\ held /\ proof /\ lexical
        /\ sealed'=TRUE
        /\ UNCHANGED <<state,event,h,row,held,proof,lexical,ready,committed,recorded>>
Publish == /\ state="Ready" /\ phase!Next /\ event'="Commit"
           /\ h=0 /\ row=0 /\ sealed
           /\ committed'=TRUE /\ recorded'=ready
           /\ UNCHANGED <<h,row,held,proof,lexical,ready,sealed>>
Next == Observe \/ CatalogueChange \/ Seal \/ Publish
PublicationSpec == Init /\ [][Next]_vars
ExactHead == ~committed \/ h=0
ExactRow == ~committed \/ row=0
SealCustody == ~sealed \/ held
SealProof == ~sealed \/ proof
SealArchive == ~sealed \/ lexical
PublicationSeal == ~committed \/ sealed
ReadinessReceipt == ~committed \/ recorded=ready
====
