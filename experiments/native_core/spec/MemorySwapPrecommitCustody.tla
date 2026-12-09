---- MODULE MemorySwapPrecommitCustody ----
EXTENDS Naturals

(* Payload obligations around the generated swap phase relation. The
   abstract ticket is the admitted raw row and head, not a second phase. *)
VARIABLES state, event, head, row, ticket, ack, profile, fence, digest, evidence
phase == INSTANCE MemorySwapPhase
vars == <<state,event,head,row,ticket,ack,profile,fence,digest,evidence>>
Init == /\ phase!Init /\ head=0 /\ row=0 /\ ticket=0
        /\ ack=FALSE /\ profile=FALSE /\ fence=FALSE /\ digest=FALSE
        /\ evidence="none"
Reserve == /\ state="Preparing" /\ phase!Next /\ event'="Snapshot"
           /\ ticket'=row /\ evidence'="none"
           /\ UNCHANGED <<head,row,ack,profile,fence,digest>>
Observe == /\ state \in {"Copying","CatchingUp"} /\ evidence="none"
           /\ head' \in 0..1 /\ row' \in 0..1
           /\ ack' \in BOOLEAN /\ profile' \in BOOLEAN
           /\ fence' \in BOOLEAN /\ digest' \in BOOLEAN
           /\ UNCHANGED <<state,event,ticket,evidence>>
Copied == /\ state="Copying" /\ phase!Next /\ event'="Copied"
          /\ head=0 /\ row=ticket /\ ack /\ profile
          /\ evidence'="copied"
          /\ UNCHANGED <<head,row,ticket,ack,profile,fence,digest>>
ReplayAdmission == /\ state="CatchingUp" /\ evidence="copied"
                   /\ evidence'="none" /\ ack'=FALSE
                   /\ UNCHANGED <<state,event,head,row,ticket,profile,fence,digest>>
ReplaySettlement == /\ state="CatchingUp" /\ evidence="none"
                    /\ head=0 /\ row=ticket /\ ack
                    /\ evidence'="replayed"
                    /\ UNCHANGED <<state,event,head,row,ticket,ack,profile,fence,digest>>
VerifyAdmission == /\ state="CatchingUp" /\ evidence="replayed"
                   /\ evidence'="none" /\ ack'=FALSE
                   /\ UNCHANGED <<state,event,head,row,ticket,profile,fence,digest>>
Verify == /\ state="CatchingUp" /\ phase!Next /\ event'="Verified"
          /\ head=0 /\ row=ticket /\ profile /\ fence /\ digest
          /\ evidence'="verified"
          /\ UNCHANGED <<head,row,ticket,ack,profile,fence,digest>>
Next == Reserve \/ Observe \/ Copied \/ ReplayAdmission \/ ReplaySettlement \/ VerifyAdmission \/ Verify
CustodySpec == Init /\ [][Next]_vars
ExactRow == evidence="none" \/ row=ticket
ExactHead == evidence="none" \/ head=0
PhysicalAck == evidence \in {"none","verified"} \/ ack
ProfileProof == evidence \notin {"copied","verified"} \/ profile
FenceProof == evidence#"verified" \/ fence
DigestProof == evidence#"verified" \/ digest
====
