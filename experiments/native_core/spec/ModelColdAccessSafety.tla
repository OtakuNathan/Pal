---- MODULE ModelColdAccessSafety ----
EXTENDS Naturals
VARIABLES registry, registryEvent, generation, genEvent, pin, running, callback, completed
Reg == INSTANCE ModelRegistryPhase WITH state <- registry, event <- registryEvent
Gen == INSTANCE ModelGenerationPhase WITH state <- generation, event <- genEvent
vars == <<registry,registryEvent,generation,genEvent,pin,running,callback,completed>>
Init == /\ Reg!Init /\ Gen!Init /\ pin=FALSE /\ running=FALSE /\ callback=FALSE /\ completed=FALSE
\* Publication and retirement are two generated transitions in one owner
\* command. The intermediate Active state exposes no service mapping.
Publish == /\ registry="Open" /\ generation="Candidate" /\ Gen!Next /\ genEvent'="Publish"
           /\ pin'=TRUE /\ UNCHANGED <<registry,registryEvent,running,callback,completed>>
Retire == /\ generation="Active" /\ Gen!Next /\ genEvent'="Retire"
          /\ UNCHANGED <<registry,registryEvent,pin,running,callback,completed>>
Discard == /\ generation="Candidate" /\ Gen!Next /\ genEvent'="Discard"
           /\ UNCHANGED <<registry,registryEvent,pin,running,callback,completed>>
Start == /\ generation="Retired" /\ pin /\ ~running /\ ~completed
         /\ running'=TRUE /\ UNCHANGED <<registry,registryEvent,generation,genEvent,pin,callback,completed>>
Drop == /\ generation="Retired" /\ pin /\ ~running /\ ~completed
        /\ pin'=FALSE /\ completed'=TRUE /\ UNCHANGED <<registry,registryEvent,generation,genEvent,running,callback>>
Deliver == /\ running /\ ~callback /\ ~completed /\ callback'=TRUE /\ completed'=TRUE
           /\ UNCHANGED <<registry,registryEvent,generation,genEvent,pin,running>>
JoinCallback == /\ running /\ callback /\ completed /\ running'=FALSE /\ callback'=FALSE /\ pin'=FALSE
                /\ UNCHANGED <<registry,registryEvent,generation,genEvent,completed>>
Shutdown == /\ registry="Open" /\ generation#"Active" /\ Reg!Next /\ registryEvent'="Shutdown"
            /\ UNCHANGED <<generation,genEvent,pin,running,callback,completed>>
Reclaim == /\ generation="Retired" /\ ~pin /\ ~running /\ ~callback
           /\ Gen!Next /\ genEvent'="Reclaim" /\ UNCHANGED <<registry,registryEvent,pin,running,callback,completed>>
JoinRegistry == /\ registry="Draining" /\ generation \in {"Candidate","Reclaimable"}
                /\ Reg!Next /\ registryEvent'="Joined" /\ UNCHANGED <<generation,genEvent,pin,running,callback,completed>>
Next == Publish \/ Retire \/ Discard \/ Start \/ Drop \/ Deliver \/ JoinCallback \/ Shutdown \/ Reclaim \/ JoinRegistry
Spec == Init /\ [][Next]_vars
PinnedWork == running => pin /\ generation="Retired"
CallbackPinned == callback => pin /\ running
NoUnloadLive == generation="Reclaimable" => ~pin /\ ~running /\ ~callback
RegistryJoined == registry="Closed" => ~pin /\ ~running /\ ~callback
====
