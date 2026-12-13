---- MODULE FileCommitGuards ----
EXTENDS FileCommitPhase, Naturals
CONSTANT UnsafeJoin
VARIABLES backend, completion, pin, applied, synced, receipt, proof, samePreimage,
          locked, stopping, closed
vars == <<state,event,backend,completion,pin,applied,synced,receipt,proof,samePreimage,locked,stopping,closed>>
CommitInit == Init /\ backend=FALSE /\ completion=FALSE /\ pin=1 /\ applied=FALSE
              /\ synced=FALSE /\ receipt="None" /\ proof=FALSE /\ samePreimage=TRUE
              /\ locked=FALSE /\ stopping=FALSE /\ closed=FALSE
Queue == /\ Next /\ event'="Queue"
         /\ UNCHANGED <<backend,completion,pin,applied,synced,receipt,proof,samePreimage,locked,stopping,closed>>
Start == /\ Next /\ event'="Start" /\ ~locked /\ backend'=TRUE /\ locked'=TRUE
         /\ UNCHANGED <<completion,pin,applied,synced,receipt,proof,samePreimage,stopping,closed>>
Write == /\ Next /\ event'="Write" /\ backend /\ locked
         /\ UNCHANGED <<backend,completion,pin,applied,synced,receipt,proof,samePreimage,locked,stopping,closed>>
Validate == /\ Next /\ event'="Validate" /\ backend /\ locked /\ samePreimage /\ proof'=TRUE
            /\ UNCHANGED <<backend,completion,pin,applied,synced,receipt,samePreimage,locked,stopping,closed>>
Replace == /\ Next /\ event'="Replace" /\ backend /\ locked /\ proof /\ applied'=TRUE
           /\ UNCHANGED <<backend,completion,pin,synced,receipt,proof,samePreimage,locked,stopping,closed>>
Sync == /\ Next /\ event'="Sync" /\ backend /\ applied /\ synced'=TRUE
        /\ UNCHANGED <<backend,completion,pin,applied,receipt,proof,samePreimage,locked,stopping,closed>>
(* Error cleanup and success both return the physical worker before publication.
   A rejected submission owns no backend request and discharges join immediately. *)
Finish == /\ Next /\ event' \in {"Finish","Fail"}
          /\ backend'=FALSE /\ locked'=FALSE
          /\ completion'=IF state \in {"Prepared","Queued"} THEN TRUE ELSE completion
          /\ UNCHANGED <<pin,applied,synced,receipt,proof,samePreimage,stopping,closed>>
Callback == /\ state="Ready" /\ ~backend /\ ~completion /\ completion'=TRUE
            /\ UNCHANGED <<state,event,backend,pin,applied,synced,receipt,proof,samePreimage,locked,stopping,closed>>
Publish == /\ Next /\ event'="Join" /\ (completion \/ UnsafeJoin)
           /\ receipt'=IF applied THEN "Applied" ELSE "NoEffect"
           /\ UNCHANGED <<backend,completion,pin,applied,synced,proof,samePreimage,locked,stopping,closed>>
Consume == /\ state="Joined" /\ pin=1 /\ pin'=0
           /\ UNCHANGED <<state,event,backend,completion,applied,synced,receipt,proof,samePreimage,locked,stopping,closed>>
Stop == /\ ~stopping /\ stopping'=TRUE
        /\ UNCHANGED <<state,event,backend,completion,pin,applied,synced,receipt,proof,samePreimage,locked,closed>>
Close == /\ stopping /\ pin=0 /\ ~closed /\ closed'=TRUE
         /\ UNCHANGED <<state,event,backend,completion,pin,applied,synced,receipt,proof,samePreimage,locked,stopping>>
(* Only cooperating writers are covered: an external preimage change requires
   the same OS lock. Arbitrary non-cooperating filesystem mutation is not proved. *)
OtherWriter == /\ ~locked /\ ~applied /\ samePreimage /\ samePreimage'=FALSE
               /\ UNCHANGED <<state,event,backend,completion,pin,applied,synced,receipt,proof,locked,stopping,closed>>
CommitSpec == CommitInit /\ [][Queue \/ Start \/ Write \/ Validate \/ Replace \/ Sync \/ Finish \/ Callback \/ Publish \/ Consume \/ Stop \/ Close \/ OtherWriter]_vars
PhysicalJoin == state="Joined" => completion /\ ~backend /\ ~locked
CallerPin == backend => pin=1
AppliedProof == applied => proof
DurabilityFact == synced => applied
TruthfulReceipt == (receipt="Applied" => applied) /\ (receipt="NoEffect" => ~applied)
ClosedQuiescent == closed => pin=0 /\ ~backend /\ completion
====
