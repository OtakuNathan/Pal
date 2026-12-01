---- MODULE ModelRegistrySafety ----
EXTENDS Naturals
VARIABLES registry, registryEvent, generation, genEvent, handles, pending,
          stack, streams, last, priorGeneration, priorRegistry
Reg == INSTANCE ModelRegistryPhase WITH state <- registry, event <- registryEvent
Gen == INSTANCE ModelGenerationPhase WITH state <- generation, event <- genEvent
Limit == 2
vars == <<registry,registryEvent,generation,genEvent,handles,pending,stack,streams,last,priorGeneration,priorRegistry>>
Init ==
  /\ Reg!Init /\ Gen!Init
  /\ handles=0 /\ pending=0 /\ stack=0 /\ streams=0
  /\ last="init" /\ priorGeneration=generation /\ priorRegistry=registry
Publish ==
  /\ registry="Open" /\ generation="Candidate"
  /\ Gen!Next /\ genEvent'="Publish" /\ last'="publish"
  /\ UNCHANGED <<registry,registryEvent,handles,pending,stack,streams>>
Discard ==
  /\ generation="Candidate" /\ Gen!Next /\ genEvent'="Discard" /\ last'="discard"
  /\ UNCHANGED <<registry,registryEvent,handles,pending,stack,streams>>
Acquire ==
  /\ registry="Open" /\ generation="Active" /\ handles<Limit
  /\ handles'=handles+1 /\ last'="acquire"
  /\ UNCHANGED <<registry,registryEvent,generation,genEvent,pending,stack,streams>>
Release ==
  /\ handles>0 /\ handles'=handles-1 /\ last'="release"
  /\ UNCHANGED <<registry,registryEvent,generation,genEvent,pending,stack,streams>>
Prepare ==
  /\ generation="Active" /\ handles>0 /\ pending<Limit
  /\ pending'=pending+1 /\ last'="prepare"
  /\ UNCHANGED <<registry,registryEvent,generation,genEvent,handles,stack,streams>>
DropPrepared ==
  /\ pending>0 /\ pending'=pending-1 /\ last'="drop"
  /\ UNCHANGED <<registry,registryEvent,generation,genEvent,handles,stack,streams>>
StartNew ==
  /\ generation="Active" /\ pending>0 /\ stack<Limit
  /\ pending'=pending-1 /\ stack'=stack+1 /\ last'="new"
  /\ UNCHANGED <<registry,registryEvent,generation,genEvent,handles,streams>>
StartSettlement ==
  /\ generation \in {"Active","Retired"} /\ handles>0 /\ stack<Limit
  /\ stack'=stack+1 /\ last'="settle"
  /\ UNCHANGED <<registry,registryEvent,generation,genEvent,handles,pending,streams>>
Return ==
  /\ stack>0 /\ stack'=stack-1 /\ streams' \in {streams,IF streams<Limit THEN streams+1 ELSE streams}
  /\ last'="return"
  /\ UNCHANGED <<registry,registryEvent,generation,genEvent,handles,pending>>
JoinStream ==
  /\ streams>0 /\ streams'=streams-1 /\ last'="stream_join"
  /\ UNCHANGED <<registry,registryEvent,generation,genEvent,handles,pending,stack>>
Retire ==
  /\ generation="Active" /\ Gen!Next /\ genEvent'="Retire" /\ last'="retire"
  /\ UNCHANGED <<registry,registryEvent,handles,pending,stack,streams>>
Shutdown ==
  /\ registry="Open" /\ Reg!Next /\ registryEvent'="Shutdown"
  /\ IF generation="Active" THEN Gen!Next /\ genEvent'="Retire"
     ELSE UNCHANGED <<generation,genEvent>>
  /\ last'="shutdown" /\ UNCHANGED <<handles,pending,stack,streams>>
Reclaim ==
  /\ generation="Retired" /\ handles=0 /\ pending=0 /\ stack=0 /\ streams=0
  /\ Gen!Next /\ genEvent'="Reclaim" /\ last'="reclaim"
  /\ UNCHANGED <<registry,registryEvent,handles,pending,stack,streams>>
JoinRegistry ==
  /\ registry="Draining" /\ generation="Reclaimable"
  /\ Reg!Next /\ registryEvent'="Joined" /\ last'="join"
  /\ UNCHANGED <<generation,genEvent,handles,pending,stack,streams>>
Next ==
  /\ (Publish \/ Discard \/ Acquire \/ Release \/ Prepare \/ DropPrepared \/ StartNew
      \/ StartSettlement \/ Return \/ JoinStream \/ Retire \/ Shutdown \/ Reclaim \/ JoinRegistry)
  /\ priorGeneration'=generation /\ priorRegistry'=registry
Spec == Init /\ [][Next]_vars
NewOnlyActive == last="new" => priorGeneration="Active" /\ priorRegistry="Open"
ReclaimSafe == generation="Reclaimable" => handles=0 /\ pending=0 /\ stack=0 /\ streams=0
ClosedJoined == registry="Closed" => generation="Reclaimable"
DrainingRetires == registry#"Open" => generation#"Active"
====
