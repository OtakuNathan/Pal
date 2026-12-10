---- MODULE HumanControlBatchSafety ----
EXTENDS ExecutionMountPhase, Naturals

VARIABLES memoryState, memoryEvent, modelState, modelEvent,
          members, generation, last, previousMembers, previousGeneration,
          held, allowed
Memory == INSTANCE ExecutionMountPhase WITH state <- memoryState, event <- memoryEvent
Model == INSTANCE ExecutionMountPhase WITH state <- modelState, event <- modelEvent
Domains == {"resident","memory","model"}
Batch == {"memory","model"}

SafetyInit ==
  /\ Init /\ Memory!Init /\ Model!Init
  /\ members={} /\ generation=0 /\ last="init"
  /\ previousMembers={} /\ previousGeneration=0
  /\ held=FALSE /\ allowed=FALSE

PublishResident ==
  /\ state="Prepared" /\ Next /\ event'="Publish"
  /\ UNCHANGED <<memoryState,memoryEvent,modelState,modelEvent,held>>
  /\ members'={"resident"} /\ generation'=generation+1
  /\ last'="resident" /\ allowed'=FALSE

InstallBatch ==
  /\ state="Published" /\ memoryState="Prepared" /\ modelState="Prepared"
  /\ Memory!Next /\ memoryEvent'="Publish"
  /\ Model!Next /\ modelEvent'="Publish"
  /\ UNCHANGED <<state,event,held>>
  /\ members'=members \cup Batch /\ generation'=generation+1
  /\ last'="install" /\ allowed'=FALSE

RejectBatch ==
  /\ state="Published" /\ memoryState="Prepared" /\ modelState="Prepared"
  /\ UNCHANGED <<state,event,memoryState,memoryEvent,modelState,modelEvent,members,generation,held>>
  /\ last'="collision" /\ allowed'=FALSE

WithdrawBatch ==
  /\ memoryState="Published" /\ modelState="Published"
  /\ Memory!Next /\ memoryEvent'="Revoke"
  /\ Model!Next /\ modelEvent'="Revoke"
  /\ UNCHANGED <<state,event,held>>
  /\ members'=members \ Batch /\ generation'=generation+1
  /\ last'="withdraw" /\ allowed'=FALSE

RejectWithdraw ==
  /\ Batch \subseteq members
  /\ UNCHANGED <<state,event,memoryState,memoryEvent,modelState,modelEvent,members,generation,held>>
  /\ last'="bad_withdraw" /\ allowed'=FALSE

Capture ==
  /\ "memory" \in members
  /\ held'=TRUE /\ allowed'=FALSE /\ last'="capture"
  /\ UNCHANGED <<state,event,memoryState,memoryEvent,modelState,modelEvent,members,generation>>

Dispatch ==
  /\ held
  /\ allowed'=("memory" \in members) /\ last'="dispatch"
  /\ UNCHANGED <<state,event,memoryState,memoryEvent,modelState,modelEvent,members,generation,held>>

SafetyNext ==
  /\ (PublishResident \/ InstallBatch \/ RejectBatch \/ WithdrawBatch \/ RejectWithdraw \/ Capture \/ Dispatch)
  /\ previousMembers'=members /\ previousGeneration'=generation

SafetySpec == SafetyInit /\ [][SafetyNext]_<<state,event,memoryState,memoryEvent,modelState,modelEvent,
  members,generation,last,previousMembers,previousGeneration,held,allowed>>

AtomicBatch == (("memory" \in members) = ("model" \in members))
MembershipCoherent ==
  /\ members \subseteq Domains
  /\ (("resident" \in members) = (state="Published"))
  /\ (("memory" \in members) = (memoryState="Published"))
  /\ (("model" \in members) = (modelState="Published"))
PreserveResident == last \in {"install","withdraw","collision","bad_withdraw"} => "resident" \in members
RefusalUntouched == last \in {"collision","bad_withdraw"} => members=previousMembers /\ generation=previousGeneration
RevisionStep == IF last \in {"resident","install","withdraw"} THEN generation=previousGeneration+1 ELSE generation=previousGeneration
ExactAdmission == allowed => held /\ "memory" \in members
====
