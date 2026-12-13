---- MODULE FileRegistryGuards ----
EXTENDS FileRegistryPhase, Naturals
CONSTANT Unsafe
VARIABLES revision, store, heldRevision, heldStore, staged, live, retired
vars == <<state,event,revision,store,heldRevision,heldStore,staged,live,retired>>
GuardInit == Init /\ revision=0 /\ store=0 /\ heldRevision=0 /\ heldStore=0
             /\ staged=FALSE /\ live=FALSE /\ retired=FALSE
Start == /\ Next /\ event'="Start" /\ heldRevision'=revision /\ heldStore'=store
         /\ UNCHANGED <<revision,store,staged,live,retired>>
Finish == /\ Next /\ event'="Finish" /\ staged'=TRUE
          /\ UNCHANGED <<revision,store,heldRevision,heldStore,live,retired>>
Sync == /\ (state="Ready" \/ (Unsafe /\ state="Running")) /\ revision<2
        /\ revision'=revision+1 /\ store'=store+1
        /\ UNCHANGED <<state,event,heldRevision,heldStore,staged,live,retired>>
Ack == /\ state="Ready" /\ staged /\ ~retired /\ live'=TRUE
       /\ UNCHANGED <<state,event,revision,store,heldRevision,heldStore,staged,retired>>
Retire == /\ state="Ready" /\ live /\ live'=FALSE /\ retired'=TRUE
          /\ UNCHANGED <<state,event,revision,store,heldRevision,heldStore,staged>>
Seal == /\ Next /\ event'="Seal" /\ live'=FALSE
        /\ UNCHANGED <<revision,store,heldRevision,heldStore,staged,retired>>
GuardSpec == GuardInit /\ [][Start \/ Finish \/ Sync \/ Ack \/ Retire \/ Seal]_vars
FrozenExecution == state="Running" => revision=heldRevision /\ store=heldStore
NoResurrection == retired => ~live
ClosedNoAuthority == state="Closed" => ~live
====
