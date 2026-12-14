---- MODULE PluginCleanupSafety ----
EXTENDS PluginCleanupPhase, Naturals
\* The membership release receipt is an external guard. The generated
\* relation owns logical cleanup and immutable historical terminal state.
VARIABLES proof, evidence, priorState, priorEvidence, last
vars == <<state,event,proof,evidence,priorState,priorEvidence,last>>
SafetyInit ==
  /\ Init /\ proof=FALSE /\ evidence=0
  /\ priorState=state /\ priorEvidence=0 /\ last="init"
ObserveRelease ==
  /\ proof'=TRUE /\ last'="observe"
  /\ UNCHANGED <<state,event,evidence>>
Begin ==
  /\ Next /\ event'="Begin"
  /\ last'="begin" /\ UNCHANGED <<proof,evidence>>
Failure ==
  /\ Next /\ event'="Failure"
  /\ evidence' \in 1..2 /\ last'="failure"
  /\ UNCHANGED proof
Release ==
  /\ proof /\ Next /\ event'="Release"
  /\ last'="release" /\ UNCHANGED <<proof,evidence>>
SafetyNext ==
  /\ (ObserveRelease \/ Begin \/ Failure \/ Release)
  /\ priorState'=state /\ priorEvidence'=evidence
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
RetirementMonotone == priorState \in {"Retiring","ReleasedRetired"} => state \in {"Retiring","ReleasedRetired"}
ImmutableAfterRelease == priorState \in {"ReleasedAvailable","ReleasedRetired"} => state=priorState /\ evidence=priorEvidence
FailureRetires == last="failure" => state="Retiring" /\ evidence>0
PreserveEvidence == last \in {"begin","release"} => evidence=priorEvidence
ProofRequired == last="release" => proof
NoFailureInAvailable == state \in {"Available","ReleasedAvailable"} => evidence=0
====
