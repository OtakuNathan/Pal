---- MODULE ApiKeyAccessSafety ----
EXTENDS Naturals
VARIABLES bindState, bindEvent, readState, readEvent, file, physical, held, settled, valid, exact, waiters, joined, admitted
B == INSTANCE ApiKeyBindingPhase WITH state <- bindState, event <- bindEvent
R == INSTANCE ApiKeyReadPhase WITH state <- readState, event <- readEvent
vars == <<bindState,bindEvent,readState,readEvent,file,physical,held,settled,valid,exact,waiters,joined,admitted>>
Init == B!Init /\ R!Init
        /\ file=FALSE /\ physical=FALSE /\ held=FALSE /\ settled=FALSE /\ valid=FALSE
        /\ exact=TRUE /\ waiters=0 /\ joined=0 /\ admitted=0
Resolve == /\ B!Next /\ bindEvent'="Resolve" /\ admitted<3
           /\ readState'="Acquiring" /\ readEvent'="NONE" /\ file' \in BOOLEAN
           /\ physical'=FALSE /\ held'=FALSE /\ settled'=FALSE /\ valid'=FALSE
           /\ waiters'=1 /\ admitted'=admitted+1
           /\ UNCHANGED <<exact,joined>>
Queue == /\ bindState="Resolving" /\ waiters<2 /\ admitted<3
         /\ waiters'=waiters+1 /\ admitted'=admitted+1
         /\ UNCHANGED <<bindState,bindEvent,readState,readEvent,file,physical,held,settled,valid,exact,joined>>
Environment == /\ bindState="Resolving" /\ ~file /\ ~settled
               /\ valid' \in BOOLEAN /\ settled'=TRUE
               /\ UNCHANGED <<bindState,bindEvent,readState,readEvent,file,physical,held,exact,waiters,joined,admitted>>
Physical == /\ bindState="Resolving" /\ file /\ ~settled /\ ~physical
            /\ physical'=TRUE
            /\ UNCHANGED <<bindState,bindEvent,readState,readEvent,file,held,settled,valid,exact,waiters,joined,admitted>>
Acquired == /\ bindState="Resolving" /\ file /\ physical /\ R!Next /\ readEvent'="Acquired"
            /\ physical'=FALSE /\ held'=TRUE /\ exact'=(exact /\ physical)
            /\ UNCHANGED <<bindState,bindEvent,file,settled,valid,waiters,joined,admitted>>
Missing == /\ bindState="Resolving" /\ file /\ physical /\ R!Next /\ readEvent'="AcquireFailed"
           /\ physical'=FALSE /\ settled'=TRUE /\ valid'=FALSE /\ exact'=(exact /\ physical)
           /\ UNCHANGED <<bindState,bindEvent,file,held,waiters,joined,admitted>>
Released == /\ bindState="Resolving" /\ file /\ physical /\ held /\ R!Next /\ readEvent'="Settled"
            /\ physical'=FALSE /\ held'=FALSE /\ settled'=TRUE /\ valid' \in BOOLEAN /\ exact'=(exact /\ physical)
            /\ UNCHANGED <<bindState,bindEvent,file,waiters,joined,admitted>>
Publish == /\ settled /\ valid /\ B!Next /\ bindEvent'="Publish"
           /\ joined'=joined+waiters /\ waiters'=0
           /\ UNCHANGED <<readState,readEvent,file,physical,held,settled,valid,exact,admitted>>
Refuse == /\ settled /\ valid /\ B!Next /\ bindEvent'="Refuse"
          /\ joined'=joined+waiters /\ waiters'=0
          /\ UNCHANGED <<readState,readEvent,file,physical,held,settled,valid,exact,admitted>>
Failed == /\ settled /\ ~valid /\ B!Next /\ bindEvent'="ResolveFailed"
          /\ joined'=joined+waiters /\ waiters'=0
          /\ UNCHANGED <<readState,readEvent,file,physical,held,settled,valid,exact,admitted>>
Next == Resolve \/ Queue \/ Environment \/ Physical \/ Acquired \/ Missing \/ Released \/ Publish \/ Refuse \/ Failed
Spec == Init /\ [][Next]_vars
NoEarlyPublication == bindState="Bound" => settled /\ valid /\ ~held /\ (~file \/ readState="Joined")
HeldExact == held => bindState="Resolving" /\ file /\ readState="Releasing"
PhysicalJoined == exact
WaitersExact == admitted=joined+waiters /\ (waiters>0 => bindState="Resolving")
====
