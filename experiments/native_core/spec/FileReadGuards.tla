---- MODULE FileReadGuards ----
EXTENDS FileReadPhase, Naturals
CONSTANTS UnsafeRevision, UnsafeJoin, UnsafeFailure, UnsafeRetire
VARIABLES sourcePending, sourceDone, renderPending, renderDone, revision, captured, committed, receipt, failed, failureReceipt, pin, stopped, closed, live, committedLive
vars == <<state,event,sourcePending,sourceDone,renderPending,renderDone,revision,captured,committed,receipt,failed,failureReceipt,pin,stopped,closed,live,committedLive>>
ReadInit == Init /\ sourcePending=FALSE /\ sourceDone=FALSE /\ renderPending=FALSE /\ renderDone=FALSE
            /\ revision=0 /\ captured=0 /\ committed=0 /\ receipt=FALSE /\ failed=FALSE /\ failureReceipt=FALSE /\ pin=1 /\ stopped=FALSE /\ closed=FALSE /\ live=TRUE /\ committedLive=FALSE
SourceSubmit == /\ state="Reading" /\ live /\ ~sourcePending /\ ~sourceDone /\ sourcePending'=TRUE
                /\ UNCHANGED <<state,event,sourceDone,renderPending,renderDone,revision,captured,committed,receipt,failed,failureReceipt,pin,stopped,closed,live,committedLive>>
SourceReturn == /\ state \in {"Reading","Refused"} /\ sourcePending /\ sourcePending'=FALSE /\ sourceDone'=TRUE
                /\ UNCHANGED <<state,event,renderPending,renderDone,revision,captured,committed,receipt,failed,failureReceipt,pin,stopped,closed,live,committedLive>>
Observe == /\ Next /\ event'="Observe" /\ sourceDone /\ ~sourcePending
           /\ UNCHANGED <<sourcePending,sourceDone,renderPending,renderDone,revision,captured,committed,receipt,failed,failureReceipt,pin,stopped,closed,live,committedLive>>
Authorize == /\ Next /\ event'="Authorize" /\ live /\ captured'=revision
             /\ UNCHANGED <<sourcePending,sourceDone,renderPending,renderDone,revision,committed,receipt,failed,failureReceipt,pin,stopped,closed,live,committedLive>>
Render == /\ Next /\ event'="Render" /\ renderPending'=TRUE
          /\ UNCHANGED <<sourcePending,sourceDone,renderDone,revision,captured,committed,receipt,failed,failureReceipt,pin,stopped,closed,live,committedLive>>
RenderReturn == /\ state \in {"Rendering","Refused"} /\ renderPending /\ renderPending'=FALSE /\ renderDone'=TRUE
                /\ UNCHANGED <<state,event,sourcePending,sourceDone,revision,captured,committed,receipt,failed,failureReceipt,pin,stopped,closed,live,committedLive>>
Complete == /\ Next /\ event'="Complete" /\ (UnsafeJoin \/ (renderDone /\ ~renderPending))
            /\ UNCHANGED <<sourcePending,sourceDone,renderPending,renderDone,revision,captured,committed,receipt,failed,failureReceipt,pin,stopped,closed,live,committedLive>>
Publish == /\ Next /\ event'="Publish" /\ (UnsafeRevision \/ captured=revision) /\ (UnsafeRetire \/ live) /\ committedLive'=live /\ committed'=revision /\ receipt'=TRUE
           /\ UNCHANGED <<sourcePending,sourceDone,renderPending,renderDone,revision,captured,failed,failureReceipt,pin,stopped,closed,live>>
Fail == /\ Next /\ event'="Fail" /\ failed'=TRUE
        /\ UNCHANGED <<sourcePending,sourceDone,renderPending,renderDone,revision,captured,committed,receipt,failureReceipt,pin,stopped,closed,live,committedLive>>
Mutation == /\ revision<2 /\ revision'=revision+1
            /\ UNCHANGED <<state,event,sourcePending,sourceDone,renderPending,renderDone,captured,committed,receipt,failed,failureReceipt,pin,stopped,closed,live,committedLive>>
FailureReceipt == /\ state="Refused" /\ ~failureReceipt /\ (UnsafeFailure \/ (~sourcePending /\ ~renderPending)) /\ failureReceipt'=TRUE
                  /\ UNCHANGED <<state,event,sourcePending,sourceDone,renderPending,renderDone,revision,captured,committed,receipt,failed,pin,stopped,closed,live,committedLive>>
Retire == /\ live /\ live'=FALSE
          /\ UNCHANGED <<state,event,sourcePending,sourceDone,renderPending,renderDone,revision,captured,committed,receipt,failed,failureReceipt,pin,stopped,closed,committedLive>>
Consume == /\ ((state="Published" /\ receipt) \/ (state="Refused" /\ failureReceipt)) /\ pin=1 /\ pin'=0
           /\ UNCHANGED <<state,event,sourcePending,sourceDone,renderPending,renderDone,revision,captured,committed,receipt,failed,failureReceipt,stopped,closed,live,committedLive>>
Stop == /\ ~stopped /\ stopped'=TRUE
        /\ UNCHANGED <<state,event,sourcePending,sourceDone,renderPending,renderDone,revision,captured,committed,receipt,failed,failureReceipt,pin,closed,live,committedLive>>
Close == /\ stopped /\ pin=0 /\ ~closed /\ closed'=TRUE
         /\ UNCHANGED <<state,event,sourcePending,sourceDone,renderPending,renderDone,revision,captured,committed,receipt,failed,failureReceipt,pin,stopped,live,committedLive>>
ReadSpec == ReadInit /\ [][SourceSubmit \/ SourceReturn \/ Observe \/ Authorize \/ Render \/ RenderReturn \/ Complete \/ Publish \/ Fail \/ FailureReceipt \/ Mutation \/ Retire \/ Consume \/ Stop \/ Close]_vars
SourceReady == state \in {"Observed","Authorized","Rendering","Rendered","Published"} => sourceDone /\ ~sourcePending
RenderReady == state \in {"Rendered","Published"} => renderDone /\ ~renderPending
CurrentAuthorization == receipt => captured=committed
CallerPin == (sourcePending \/ renderPending) => pin=1
ClosedQuiescent == closed => pin=0 /\ ~sourcePending /\ ~renderPending
NoFailedProof == failed => ~receipt
FailureJoined == failureReceipt => ~sourcePending /\ ~renderPending
PublishedLive == receipt => committedLive
====
