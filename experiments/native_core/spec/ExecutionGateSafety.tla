---- MODULE ExecutionGateSafety ----
EXTENDS ExecutionGatePhase, Naturals
VARIABLES readers, writer, waiting, priorWaiting, last

(* Bounded occupancy: up to two readers and two waiting writers.
   The generated relation specifies the phase, while the dynamic
   counts and writer-preference predicates are explicit guards. *)
SafetyInit ==
  /\ Init /\ readers=0 /\ writer=0 /\ waiting=0
  /\ priorWaiting=0 /\ last="none"

QueueWriter ==
  /\ waiting < 2
  /\ waiting' = waiting + 1
  /\ UNCHANGED <<state,event,readers,writer>>
  /\ last' = "queue"

WithdrawWriter ==
  /\ waiting > 0
  /\ waiting' = waiting - 1
  /\ UNCHANGED <<state,event,readers,writer>>
  /\ last' = "withdraw"

ReadFirst ==
  /\ event' = "FirstReader"
  /\ readers=0 /\ writer=0 /\ waiting=0
  /\ readers'=1 /\ UNCHANGED <<writer,waiting>>
  /\ last' = "grant_reader"

ReadMore ==
  /\ event' = "MoreReader"
  /\ readers=1 /\ writer=0 /\ waiting=0
  /\ readers'=2 /\ UNCHANGED <<writer,waiting>>
  /\ last' = "grant_reader"

ReadRelease ==
  /\ event' = "ReleaseReader"
  /\ readers=2 /\ writer=0
  /\ readers'=1 /\ UNCHANGED <<writer,waiting>>
  /\ last' = "release_reader"

ReadLast ==
  /\ event' = "LastReader"
  /\ readers=1 /\ writer=0
  /\ readers'=0 /\ UNCHANGED <<writer,waiting>>
  /\ last' = "release_reader"

WriteGrant ==
  /\ event' = "Writer"
  /\ readers=0 /\ writer=0 /\ waiting>0
  /\ writer'=1 /\ waiting'=waiting-1 /\ UNCHANGED readers
  /\ last' = "grant_writer"

WriteRelease ==
  /\ event' = "ReleaseWriter"
  /\ readers=0 /\ writer=1
  /\ writer'=0 /\ UNCHANGED <<readers,waiting>>
  /\ last' = "release_writer"

GateStep ==
  /\ Next
  /\ (ReadFirst \/ ReadMore \/ ReadRelease \/ ReadLast \/ WriteGrant \/ WriteRelease)

SafetyNext ==
  /\ (QueueWriter \/ WithdrawWriter \/ GateStep)
  /\ priorWaiting'=waiting

SafetySpec ==
  SafetyInit /\ [][SafetyNext]_<<state,event,readers,writer,waiting,priorWaiting,last>>

NoOverlap == writer=1 => readers=0
PhaseCoherent ==
  /\ (state="Idle") = (readers=0 /\ writer=0)
  /\ (state="Shared") = (readers>0 /\ writer=0)
  /\ (state="Exclusive") = (writer=1 /\ readers=0)
WriterPreferred == last="grant_reader" => priorWaiting=0
====
