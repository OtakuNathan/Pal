---- MODULE FileIoGuards ----
EXTENDS FileIoPhase, Naturals
CONSTANTS UnsafeJoin, UnsafePartial
VARIABLES backend, completion, handle, consumed, bytes, eof, failed, receipt, returned, pin, stopping, closed
vars == <<state,event,backend,completion,handle,consumed,bytes,eof,failed,receipt,returned,pin,stopping,closed>>
IoInit == Init /\ backend=FALSE /\ completion=FALSE /\ handle=FALSE /\ consumed=FALSE
          /\ bytes=0 /\ eof=FALSE /\ failed=FALSE /\ receipt=FALSE /\ returned=0
          /\ pin=1 /\ stopping=FALSE /\ closed=FALSE
Queue == /\ Next /\ event'="Queue"
         /\ UNCHANGED <<backend,completion,handle,consumed,bytes,eof,failed,receipt,returned,pin,stopping,closed>>
Start == /\ Next /\ event'="Start" /\ backend'=TRUE
         /\ UNCHANGED <<completion,handle,consumed,bytes,eof,failed,receipt,returned,pin,stopping,closed>>
Refuse == /\ Next /\ event'="Refuse" /\ ~backend /\ completion'=TRUE /\ failed'=TRUE
          /\ UNCHANGED <<backend,handle,consumed,bytes,eof,receipt,returned,pin,stopping,closed>>
Open == /\ state="Working" /\ ~handle /\ ~consumed /\ ~failed /\ handle'=TRUE
        /\ UNCHANGED <<state,event,backend,completion,consumed,bytes,eof,failed,receipt,returned,pin,stopping,closed>>
Read == /\ state="Working" /\ handle /\ ~eof /\ ~failed /\ bytes<2 /\ bytes'=bytes+1
        /\ UNCHANGED <<state,event,backend,completion,handle,consumed,eof,failed,receipt,returned,pin,stopping,closed>>
End == /\ state="Working" /\ handle /\ ~eof /\ ~failed /\ eof'=TRUE
       /\ UNCHANGED <<state,event,backend,completion,handle,consumed,bytes,failed,receipt,returned,pin,stopping,closed>>
Error == /\ state="Working" /\ ~failed /\ failed'=TRUE
         /\ UNCHANGED <<state,event,backend,completion,handle,consumed,bytes,eof,receipt,returned,pin,stopping,closed>>
(* A close attempt consumes the fd exactly once, even when its result is an
   error. The model does not assert arbitrary OS close/crash guarantees. *)
CloseHandle == /\ state="Working" /\ handle /\ (eof \/ failed) /\ handle'=FALSE /\ consumed'=TRUE
               /\ UNCHANGED <<state,event,backend,completion,bytes,eof,failed,receipt,returned,pin,stopping,closed>>
Finish == /\ Next /\ event'="Finish" /\ ~handle /\ (eof \/ failed) /\ backend'=FALSE
          /\ UNCHANGED <<completion,handle,consumed,bytes,eof,failed,receipt,returned,pin,stopping,closed>>
Callback == /\ state="Ready" /\ ~backend /\ ~completion /\ completion'=TRUE
            /\ UNCHANGED <<state,event,backend,handle,consumed,bytes,eof,failed,receipt,returned,pin,stopping,closed>>
Publish == /\ Next /\ event'="Join" /\ (completion \/ UnsafeJoin) /\ receipt'=TRUE
           /\ returned'=IF failed /\ ~UnsafePartial THEN 0 ELSE bytes
           /\ UNCHANGED <<backend,completion,handle,consumed,bytes,eof,failed,pin,stopping,closed>>
Consume == /\ state="Joined" /\ pin=1 /\ pin'=0
           /\ UNCHANGED <<state,event,backend,completion,handle,consumed,bytes,eof,failed,receipt,returned,stopping,closed>>
Stop == /\ ~stopping /\ stopping'=TRUE
        /\ UNCHANGED <<state,event,backend,completion,handle,consumed,bytes,eof,failed,receipt,returned,pin,closed>>
Close == /\ stopping /\ pin=0 /\ ~closed /\ closed'=TRUE
         /\ UNCHANGED <<state,event,backend,completion,handle,consumed,bytes,eof,failed,receipt,returned,pin,stopping>>
IoSpec == IoInit /\ [][Queue \/ Start \/ Refuse \/ Open \/ Read \/ End \/ Error \/ CloseHandle \/ Finish \/ Callback \/ Publish \/ Consume \/ Stop \/ Close]_vars
PhysicalJoin == receipt => completion /\ ~backend /\ ~handle
CallerPin == backend => pin=1
NoPartial == receipt /\ failed => returned=0
SuccessComplete == receipt /\ ~failed => eof /\ consumed
ClosedQuiescent == closed => pin=0 /\ completion /\ ~backend /\ ~handle
====
