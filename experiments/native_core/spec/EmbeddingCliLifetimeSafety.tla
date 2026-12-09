---- MODULE EmbeddingCliLifetimeSafety ----
EXTENDS Naturals
\* Resource guards at the offline CLI around the existing migration
\* coordinator. No new business state topology is introduced.
VARIABLES busy, needsProvider, held, attempts, bound, finished, retired, released, success, exited
vars == <<busy, needsProvider, held, attempts, bound, finished, retired, released, success, exited>>
Init ==
  /\ busy \in BOOLEAN /\ needsProvider \in BOOLEAN
  /\ held=FALSE /\ attempts=0 /\ bound=FALSE /\ finished=FALSE
  /\ retired=FALSE /\ released=FALSE /\ success=FALSE /\ exited=FALSE
Acquire ==
  /\ ~busy /\ ~held /\ ~released /\ ~exited
  /\ held'=TRUE
  /\ UNCHANGED <<busy,needsProvider,attempts,bound,finished,retired,released,success,exited>>
Open ==
  /\ held /\ needsProvider /\ attempts=0 /\ ~finished
  /\ attempts'=attempts+1 /\ bound' \in BOOLEAN
  /\ UNCHANGED <<busy,needsProvider,held,finished,retired,released,success,exited>>
Finish ==
  /\ held /\ ~finished /\ (~needsProvider \/ attempts>0)
  /\ finished'=TRUE
  /\ UNCHANGED <<busy,needsProvider,held,attempts,bound,retired,released,success,exited>>
Retire ==
  /\ held /\ finished /\ ~retired
  /\ retired'=TRUE
  /\ UNCHANGED <<busy,needsProvider,held,attempts,bound,finished,released,success,exited>>
Release ==
  /\ held /\ finished /\ retired
  /\ held'=FALSE /\ released'=TRUE
  /\ UNCHANGED <<busy,needsProvider,attempts,bound,finished,retired,success,exited>>
ReportSuccess ==
  /\ released /\ retired /\ (~needsProvider \/ bound)
  /\ success'=TRUE /\ exited'=TRUE
  /\ UNCHANGED <<busy,needsProvider,held,attempts,bound,finished,retired,released>>
ExitUnconfirmed ==
  /\ held /\ finished /\ ~retired /\ ~exited
  /\ exited'=TRUE
  /\ UNCHANGED <<busy,needsProvider,held,attempts,bound,finished,retired,released,success>>
Next == /\ ~exited /\ (Acquire \/ Open \/ Finish \/ Retire \/ Release \/ ReportSuccess \/ ExitUnconfirmed)
Spec == Init /\ [][Next]_vars
NoBusyEffects == busy => ~held /\ attempts=0
NoPhysicalWithoutLease == attempts>0 /\ ~retired => held
LazyProvider == ~needsProvider => attempts=0
NoRepeatedOpen == attempts<=1
ExactRetirement == released => retired /\ finished
SuccessJoined == success => released /\ retired /\ (~needsProvider \/ bound)
====
