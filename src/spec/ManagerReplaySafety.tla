---- MODULE ManagerReplaySafety ----
EXTENDS ManagerReplayPhase, Naturals
\* One retained request identity and its scope, with a bounded proof ledger.
\* The desired scope may disappear while a request is live; this does not
\* remove the active receipt. Retirement describes actual deletion of the
\* joined record, not a transport submission or cancellation decision.
VARIABLES present, desired, proofs, seeds, retiredWhileKept, reservedAtLimit
vars == <<state,event,present,desired,proofs,seeds,retiredWhileKept,reservedAtLimit>>
Limit == 2
SafetyInit ==
  /\ Init /\ present=FALSE /\ desired=TRUE /\ proofs=0 /\ seeds=0
  /\ retiredWhileKept=FALSE /\ reservedAtLimit=FALSE
Reserve ==
  /\ state="Free" /\ Next /\ event'="Reserve" /\ ~present
  /\ proofs < Limit
  /\ present'=TRUE /\ reservedAtLimit'=(proofs=Limit)
  /\ UNCHANGED <<desired,proofs,seeds,retiredWhileKept>>
Join ==
  /\ state="Live" /\ Next /\ event'="Join"
  /\ UNCHANGED <<present,desired,proofs,seeds,retiredWhileKept,reservedAtLimit>>
Retire ==
  /\ state="Joined" /\ Next /\ event'="Retire" /\ ~desired
  /\ present'=FALSE /\ proofs'=0 /\ seeds'=0 /\ retiredWhileKept'=desired
  /\ UNCHANGED <<desired,reservedAtLimit>>
Close ==
  /\ state="Joined" /\ Next /\ event'="Retire"
  /\ present'=FALSE /\ proofs'=0 /\ seeds'=0
  /\ UNCHANGED <<desired,retiredWhileKept,reservedAtLimit>>
Demand ==
  /\ state # "Retired" /\ desired' \in BOOLEAN
  /\ UNCHANGED <<state,event,present,proofs,seeds,retiredWhileKept,reservedAtLimit>>
Seed ==
  /\ state # "Retired" /\ seeds=0
  /\ proofs' \in proofs..Limit /\ seeds'=seeds+1
  /\ UNCHANGED <<state,event,present,desired,retiredWhileKept,reservedAtLimit>>
Remember ==
  /\ state # "Retired" /\ proofs<Limit /\ proofs'=proofs+1
  /\ UNCHANGED <<state,event,present,desired,seeds,retiredWhileKept,reservedAtLimit>>
SafetyNext == Reserve \/ Join \/ Retire \/ Close \/ Demand \/ Seed \/ Remember
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
IdentityPresent == present = (state \in {"Live","Joined"})
RetirementFence == ~retiredWhileKept
ReserveCapacity == ~reservedAtLimit
BoundedProofs == proofs \in 0..Limit
OneSeed == seeds \in 0..1
RetiredEmpty == state="Retired" => (proofs=0 /\ seeds=0)
====
