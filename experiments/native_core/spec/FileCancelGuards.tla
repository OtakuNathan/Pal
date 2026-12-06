---- MODULE FileCancelGuards ----
EXTENDS FileCommitPhase, Naturals
CONSTANTS UnsafeEarly, UnsafeLoss
VARIABLES pending, accepted, cancelled, receipt, pin, stopped, closed, applied, synced, resultApplied, resultSynced
vars == <<state,event,pending,accepted,cancelled,receipt,pin,stopped,closed,applied,synced,resultApplied,resultSynced>>
WorkInit == Init /\ pending=FALSE /\ accepted=FALSE /\ cancelled=FALSE /\ receipt=FALSE /\ pin=1 /\ stopped=FALSE /\ closed=FALSE
            /\ applied=FALSE /\ synced=FALSE /\ resultApplied=FALSE /\ resultSynced=FALSE
QueueWork == /\ Next /\ event'="Queue" /\ ~cancelled /\ pending'=TRUE
             /\ UNCHANGED <<accepted,cancelled,receipt,pin,stopped,closed,applied,synced,resultApplied,resultSynced>>
AdmitWork == /\ state="Queued" /\ ~cancelled /\ ~accepted /\ accepted'=TRUE
             /\ UNCHANGED <<state,event,pending,cancelled,receipt,pin,stopped,closed,applied,synced,resultApplied,resultSynced>>
StartWork == /\ Next /\ event'="Start" /\ accepted
             /\ UNCHANGED <<pending,accepted,cancelled,receipt,pin,stopped,closed,applied,synced,resultApplied,resultSynced>>
Progress == /\ Next /\ event' \notin {"Queue","Start","Replace","Sync","Join"}
            /\ UNCHANGED <<pending,accepted,cancelled,receipt,pin,stopped,closed,applied,synced,resultApplied,resultSynced>>
ReplaceWork == /\ Next /\ event'="Replace" /\ applied'=TRUE
               /\ UNCHANGED <<pending,accepted,cancelled,receipt,pin,stopped,closed,synced,resultApplied,resultSynced>>
SyncWork == /\ Next /\ event'="Sync" /\ synced'=TRUE
            /\ UNCHANGED <<pending,accepted,cancelled,receipt,pin,stopped,closed,applied,resultApplied,resultSynced>>
FFCancel == /\ ~cancelled /\ cancelled'=TRUE
            /\ UNCHANGED <<state,event,pending,accepted,receipt,pin,stopped,closed,applied,synced,resultApplied,resultSynced>>
PhysicalReturn == /\ state="Ready" /\ pending /\ pending'=FALSE
                  /\ UNCHANGED <<state,event,accepted,cancelled,receipt,pin,stopped,closed,applied,synced,resultApplied,resultSynced>>
JoinWork == /\ Next /\ event'="Join" /\ ~pending
            /\ UNCHANGED <<pending,accepted,cancelled,receipt,pin,stopped,closed,applied,synced,resultApplied,resultSynced>>
Publish == /\ ~receipt /\ (state="Joined" \/ (UnsafeEarly /\ cancelled)) /\ receipt'=TRUE
           /\ resultApplied'=(IF UnsafeLoss /\ cancelled THEN FALSE ELSE applied)
           /\ resultSynced'=(IF UnsafeLoss /\ cancelled THEN FALSE ELSE synced)
           /\ UNCHANGED <<state,event,pending,accepted,cancelled,pin,stopped,closed,applied,synced>>
RefuseBeforeWork == /\ state="Prepared" /\ cancelled /\ ~receipt /\ receipt'=TRUE
                    /\ UNCHANGED <<state,event,pending,accepted,cancelled,pin,stopped,closed,applied,synced,resultApplied,resultSynced>>
Consume == /\ receipt /\ pin=1 /\ pin'=0
           /\ UNCHANGED <<state,event,pending,accepted,cancelled,receipt,stopped,closed,applied,synced,resultApplied,resultSynced>>
Stop == /\ ~stopped /\ stopped'=TRUE
        /\ UNCHANGED <<state,event,pending,accepted,cancelled,receipt,pin,closed,applied,synced,resultApplied,resultSynced>>
Close == /\ stopped /\ pin=0 /\ ~closed /\ closed'=TRUE
         /\ UNCHANGED <<state,event,pending,accepted,cancelled,receipt,pin,stopped,applied,synced,resultApplied,resultSynced>>
WorkSpec == WorkInit /\ [][QueueWork \/ AdmitWork \/ StartWork \/ Progress \/ ReplaceWork \/ SyncWork \/ FFCancel \/ PhysicalReturn \/ JoinWork \/ Publish \/ RefuseBeforeWork \/ Consume \/ Stop \/ Close]_vars
PhysicalJoin == receipt => ~pending
EffectReceipt == receipt => resultApplied=applied /\ resultSynced=synced
CallerPin == pending => pin=1
ClosedQuiescent == closed => pin=0 /\ ~pending
====
