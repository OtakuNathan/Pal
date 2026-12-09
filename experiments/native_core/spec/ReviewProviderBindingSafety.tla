---- MODULE ReviewProviderBindingSafety ----
EXTENDS LocalResidentTextPhase, Naturals

\* Native review and physical channel share one optional language image.
\* The generated local phase owns the physical lifecycle; these facts
\* abstract the existing provider operation and its durable receipt.
VARIABLES active, approved, generationOK, sourceOK, receipt, calls, settled, finalized, rootHeld, last
vars == <<state,event,active,approved,generationOK,sourceOK,receipt,calls,settled,finalized,rootHeld,last>>
ReviewInit ==
  /\ Init /\ active=FALSE /\ approved=FALSE /\ generationOK=FALSE /\ sourceOK=FALSE
  /\ receipt=FALSE /\ calls=0 /\ settled=FALSE /\ finalized=FALSE /\ rootHeld=TRUE /\ last="init"
Start ==
  /\ Next /\ event'="Start" /\ last'="start"
  /\ UNCHANGED <<active,approved,generationOK,sourceOK,receipt,calls,settled,finalized,rootHeld>>
Review ==
  /\ state="Serving" /\ ~active /\ ~settled
  /\ active'=TRUE /\ generationOK' \in BOOLEAN /\ sourceOK' \in BOOLEAN /\ last'="review"
  /\ UNCHANGED <<state,event,approved,receipt,calls,settled,finalized,rootHeld>>
Approve ==
  /\ active /\ ~approved
  /\ approved'=TRUE /\ last'="approve"
  /\ UNCHANGED <<state,event,active,generationOK,sourceOK,receipt,calls,settled,finalized,rootHeld>>
Commit ==
  /\ active /\ approved /\ generationOK /\ sourceOK /\ ~receipt /\ calls<2
  /\ receipt'=TRUE /\ calls'=calls+1 /\ last'="commit"
  /\ UNCHANGED <<state,event,active,approved,generationOK,sourceOK,settled,finalized,rootHeld>>
Settle ==
  /\ active /\ receipt
  /\ settled'=TRUE /\ last'="settle"
  /\ UNCHANGED <<state,event,active,approved,generationOK,sourceOK,receipt,calls,finalized,rootHeld>>
JoinReview ==
  /\ active /\ active'=FALSE /\ last'="review_join"
  /\ UNCHANGED <<state,event,approved,generationOK,sourceOK,receipt,calls,settled,finalized,rootHeld>>
ClosePhysical ==
  /\ Next /\ event' \in {"Stop","Close","Joined"} /\ last'="physical"
  /\ UNCHANGED <<active,approved,generationOK,sourceOK,receipt,calls,settled,finalized,rootHeld>>
Finalize ==
  /\ state="Closed" /\ ~active /\ ~finalized
  /\ finalized'=TRUE /\ rootHeld'=FALSE /\ last'="finalize"
  /\ UNCHANGED <<state,event,active,approved,generationOK,sourceOK,receipt,calls,settled>>
ReviewNext == Start \/ Review \/ Approve \/ Commit \/ Settle \/ JoinReview \/ ClosePhysical \/ Finalize
ReviewSpec == ReviewInit /\ [][ReviewNext]_vars
ExactApproval == last="commit" => approved
ExactGeneration == last="commit" => generationOK
ExactSource == last="commit" => sourceOK
NoRepeatedCommittedBatch == calls<=1
SettlementReceipt == settled => receipt
FinalizeAfterBoth == finalized => state="Closed" /\ ~active
RootWhileActive == active => rootHeld /\ ~finalized
====
