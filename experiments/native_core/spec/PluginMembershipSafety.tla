---- MODULE PluginMembershipSafety ----
EXTENDS PluginMembershipPhase, Naturals
\* One name, successive exact tickets. The generated relation governs
\* vacant/generation/rollback membership. Physical cleanup is a guard
\* supplied by the already joined scope/extension receipt, not inferred.
VARIABLES serial, genSerial, ticket, generation, selected, selectedKind, joined,
          priorState, priorTicket, priorSerial, priorGen, last
Limit == 3
vars == <<state,event,serial,genSerial,ticket,generation,selected,selectedKind,joined,
          priorState,priorTicket,priorSerial,priorGen,last>>
SafetyInit ==
  /\ Init /\ serial=0 /\ genSerial=0 /\ ticket=0 /\ generation=0
  /\ selected=0 /\ selectedKind="Generation" /\ joined=FALSE
  /\ priorState=state /\ priorTicket=0 /\ priorSerial=0 /\ priorGen=0 /\ last="init"
ClaimGeneration ==
  /\ serial<Limit /\ Next /\ event'="ClaimGeneration"
  /\ serial'=serial+1 /\ ticket'=serial'
  /\ genSerial'=genSerial+1 /\ generation'=genSerial'
  /\ last'="claim-generation"
  /\ UNCHANGED <<selected,selectedKind,joined>>
ClaimRollback ==
  /\ serial<Limit /\ Next /\ event'="ClaimRollback"
  /\ serial'=serial+1 /\ ticket'=serial'
  /\ generation'=0 /\ genSerial'=genSerial /\ last'="claim-rollback"
  /\ UNCHANGED <<selected,selectedKind,joined>>
Observe ==
  /\ selected' \in 0..Limit /\ selectedKind' \in {"Generation","Rollback"} /\ joined' \in BOOLEAN
  /\ last'="observe"
  /\ UNCHANGED <<state,event,serial,genSerial,ticket,generation>>
Release ==
  /\ selected=ticket /\ selectedKind=state /\ joined
  /\ Next /\ event' \in {"ReleaseGeneration","ReleaseRollback"}
  /\ ticket'=0 /\ generation'=0 /\ last'="release"
  /\ UNCHANGED <<serial,genSerial,selected,selectedKind,joined>>
SafetyNext ==
  /\ (ClaimGeneration \/ ClaimRollback \/ Observe \/ Release)
  /\ priorState'=state /\ priorTicket'=ticket /\ priorSerial'=serial /\ priorGen'=genSerial
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
SlotConsistency ==
  /\ (state="Vacant" <=> ticket=0)
  /\ (state="Generation" <=> generation>0)
FreshClaim == last \in {"claim-generation","claim-rollback"} => priorState="Vacant"
FreshTicket == last \in {"claim-generation","claim-rollback"} => ticket>priorSerial
GenerationAllocation == last="claim-generation" => genSerial=priorGen+1 /\ generation=genSerial
RollbackDoesNotAllocateGeneration == last="claim-rollback" => genSerial=priorGen
ExactRelease == last="release" => selected=priorTicket
ExactKind == last="release" => selectedKind=priorState
CleanupRequired == last="release" => joined
====
