---- MODULE LogicalRestoreSafety ----
EXTENDS LogicalRestorePhase, Naturals
VARIABLES candidate, nextId, current, replacement, priorCurrent, priorCandidate, attempted, last

(* Two non-recycled candidates. The detached value does not become the store
   until the exact Prepared candidate publishes. Mutations discard it; a
   subsequent prepare also discards a previous candidate before replacing it. *)
SafetyInit ==
  /\ Init /\ candidate=0 /\ nextId=1 /\ current=0 /\ replacement=0
  /\ priorCurrent=0 /\ priorCandidate=0 /\ attempted=0 /\ last="init"

Prepare ==
  /\ nextId<=2
  /\ \E value \in 0..1:
       /\ candidate'=nextId /\ nextId'=nextId+1 /\ replacement'=value
  /\ state'="Prepared" /\ event'="NONE"
  /\ UNCHANGED current
  /\ last'="prepare" /\ attempted'=0

Mutate ==
  /\ \E value \in 0..1: current'=value
  /\ IF candidate#0 THEN Next /\ event'="Discard"
     ELSE UNCHANGED <<state,event>>
  /\ candidate'=0 /\ UNCHANGED <<nextId,replacement>>
  /\ last'="mutate" /\ attempted'=0

Install ==
  /\ \E requested \in 1..2:
       /\ attempted'=requested
       /\ IF candidate#0 /\ requested=candidate THEN
            /\ Next /\ event'="Publish" /\ current'=replacement
            /\ candidate'=0 /\ last'="installed"
          ELSE
            /\ UNCHANGED <<state,event,current,candidate>>
            /\ last'="refused"
  /\ UNCHANGED <<nextId,replacement>>

SafetyNext ==
  /\ (Prepare \/ Mutate \/ Install)
  /\ priorCurrent'=current /\ priorCandidate'=candidate

SafetySpec == SafetyInit /\ [][SafetyNext]_<<state,event,candidate,nextId,current,replacement,priorCurrent,priorCandidate,attempted,last>>
CandidateCoherent == candidate#0 => state="Prepared"
NoStalePublish == last="installed" => priorCandidate#0 /\ attempted=priorCandidate
RejectedUnchanged == last="refused" => current=priorCurrent /\ candidate=priorCandidate
MutationDiscards == last="mutate" => candidate=0
====
