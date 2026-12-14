---- MODULE PendingControlSafety ----
EXTENDS PendingControlPhase, Naturals
VARIABLES generation, now, deadline, confirmed, granted, attempted, last,
          priorGeneration, priorState, priorDeadline, priorConfirmed

(* Two distinct draft identities, bounded clock and deadlines. The generated
   relation owns all lifecycle transitions. Clock and exact-token admission
   are explicit runtime payload guards, not intrinsic Jacquard properties. *)
Executing == {"ExecutingGeneric","ExecutingModel"}
Live == {"Waiting","Confirm","Think","ExecutingGeneric","ExecutingModel"}
EntryEvents == {"ConfirmCompact","BeginGeneric","BeginModel"}

SafetyInit ==
  /\ Init /\ generation=1 /\ now=0 /\ deadline=2
  /\ confirmed=FALSE /\ granted=FALSE /\ attempted=0 /\ last="init"
  /\ priorGeneration=1 /\ priorState=state /\ priorDeadline=2 /\ priorConfirmed=FALSE

Advance ==
  /\ \E token \in {1,2}, action \in Events:
     /\ token=generation
     /\ Next /\ event'=action
     /\ (action \in EntryEvents => now<deadline)
     /\ (action="Expire" => now>=deadline)
     /\ (action="NeedCompact" => ~confirmed)
     /\ confirmed'=IF action="ConfirmCompact" THEN TRUE ELSE confirmed
     /\ last'=action /\ attempted'=token /\ granted'=TRUE
  /\ UNCHANGED <<generation,now,deadline>>

Renew ==
  /\ state \in Live
  /\ \E token \in {1,2}, due \in {1,2,3}:
     /\ token=generation /\ deadline'=due /\ attempted'=token
  /\ last'="renew" /\ granted'=TRUE
  /\ UNCHANGED <<state,event,generation,now,confirmed>>

Tick ==
  /\ now<3 /\ now'=now+1
  /\ last'="tick" /\ granted'=FALSE /\ attempted'=0
  /\ UNCHANGED <<state,event,generation,deadline,confirmed>>

Replace ==
  /\ state="Retired" /\ generation<2
  /\ state'="Prepared" /\ event'="NONE" /\ generation'=generation+1
  /\ deadline'=3 /\ confirmed'=FALSE
  /\ last'="replace" /\ granted'=FALSE /\ attempted'=0
  /\ UNCHANGED now

Reject ==
  /\ \E token \in {1,2}: token#generation /\ attempted'=token
  /\ last'="reject" /\ granted'=FALSE
  /\ UNCHANGED <<state,event,generation,now,deadline,confirmed>>

SafetyNext ==
  /\ (Advance \/ Renew \/ Tick \/ Replace \/ Reject)
  /\ priorGeneration'=generation /\ priorState'=state
  /\ priorDeadline'=deadline /\ priorConfirmed'=confirmed

SafetySpec ==
  SafetyInit /\ [][SafetyNext]_<<state,event,generation,now,deadline,confirmed,
    granted,attempted,last,priorGeneration,priorState,priorDeadline,priorConfirmed>>

NoStaleAdvance == granted => attempted=priorGeneration
NoEarlyExpiry == last="Expire" => now>=priorDeadline /\ priorState \notin Executing
NoExpiredEntry == last \in EntryEvents => now<priorDeadline
NoConfirmedReversal == last="NeedCompact" => ~priorConfirmed
ConfirmationDurable == priorConfirmed /\ last#"replace" => confirmed
RetiredIdentityNotReused == priorState="Retired" /\ state#"Retired" => generation=priorGeneration+1
====
