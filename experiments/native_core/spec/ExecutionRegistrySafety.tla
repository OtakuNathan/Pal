---- MODULE ExecutionRegistrySafety ----
EXTENDS ExecutionMountPhase, Naturals
VARIABLES otherState, otherEvent, members, revision,
          priorState, priorOther, priorMembers, priorRevision, last, base,
          attempt, granted
Other == INSTANCE ExecutionMountPhase WITH state <- otherState, event <- otherEvent

(* Two issued mount identities and two committed revisions. This uses
   the emitted transition relation for both tokens. Publication changes
   the complete membership and all affected phases in one owner step.
   A grant is linearized at the FF owner's receipt decision. *)
SafetyInit ==
  /\ Init /\ Other!Init
  /\ members={} /\ revision=0
  /\ priorState=state /\ priorOther=otherState
  /\ priorMembers=members /\ priorRevision=revision
  /\ last="init" /\ base=0 /\ attempt=0 /\ granted=FALSE

StepFirst(selected) ==
  IF 1 \in selected \ members THEN
    Next /\ event'="Publish"
  ELSE IF 1 \in members \ selected /\ state # "Revoked" THEN
    Next /\ event'="Revoke"
  ELSE UNCHANGED <<state,event>>

StepOther(selected) ==
  IF 2 \in selected \ members THEN
    Other!Next /\ otherEvent'="Publish"
  ELSE IF 2 \in members \ selected /\ otherState # "Revoked" THEN
    Other!Next /\ otherEvent'="Revoke"
  ELSE UNCHANGED <<otherState,otherEvent>>

Publish ==
  /\ revision<2
  /\ \E expected \in 0..2, selected \in SUBSET {1,2}:
       /\ expected=revision
       /\ (1 \in selected \ members => state="Prepared")
       /\ (2 \in selected \ members => otherState="Prepared")
       /\ StepFirst(selected) /\ StepOther(selected)
       /\ members'=selected /\ revision'=revision+1
       /\ base'=expected
  /\ last'="publish" /\ attempt'=0 /\ granted'=FALSE

RevokeOrPrivate ==
  /\ (\/ /\ Next /\ event' \in {"Revoke","ActivatePrivate"}
          /\ UNCHANGED <<otherState,otherEvent>>
      \/ /\ Other!Next /\ otherEvent' \in {"Revoke","ActivatePrivate"}
          /\ UNCHANGED <<state,event>>)
  /\ UNCHANGED <<members,revision,base>>
  /\ last'="token" /\ attempt'=0 /\ granted'=FALSE

Admit ==
  /\ \E selected \in {1,2}:
       /\ attempt'=selected
       /\ granted' = (IF selected=1 THEN state \in {"Published","Private"}
                      ELSE otherState \in {"Published","Private"})
  /\ UNCHANGED <<state,event,otherState,otherEvent,members,revision,base>>
  /\ last'="admit"

SafetyNext ==
  /\ (Publish \/ RevokeOrPrivate \/ Admit)
  /\ priorState'=state /\ priorOther'=otherState
  /\ priorMembers'=members /\ priorRevision'=revision

SafetySpec ==
  SafetyInit /\ [][SafetyNext]_<<state,event,otherState,otherEvent,members,revision,
    priorState,priorOther,priorMembers,priorRevision,last,base,attempt,granted>>

MembershipCoherent ==
  /\ (state="Published" => 1 \in members)
  /\ (otherState="Published" => 2 \in members)
  /\ (1 \in members => state \in {"Published","Revoked"})
  /\ (2 \in members => otherState \in {"Published","Revoked"})
AtomicWithdrawal ==
  /\ (1 \in priorMembers \ members => state="Revoked")
  /\ (2 \in priorMembers \ members => otherState="Revoked")
NoRevival ==
  /\ (priorState="Revoked" => state="Revoked")
  /\ (priorOther="Revoked" => otherState="Revoked")
RevisionCAS ==
  IF last="publish" THEN base=priorRevision /\ revision=priorRevision+1
  ELSE revision=priorRevision
NoStaleAdmission ==
  granted => (IF attempt=1 THEN state \in {"Published","Private"}
              ELSE otherState \in {"Published","Private"})
====
