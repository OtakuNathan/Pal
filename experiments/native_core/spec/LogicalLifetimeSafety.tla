---- MODULE LogicalLifetimeSafety ----
EXTENDS LogicalLifetimePhase
VARIABLES ownerState, ownerEvent, owned, priorState, priorOwner, last
Owner == INSTANCE LogicalLifetimePhase WITH state <- ownerState, event <- ownerEvent

(* One store and one contained execution lifetime. Data operations are
   abstracted to one persisted authority bit. Restore changes the selected
   incarnation under a separate controlled owner transaction. *)
SafetyInit ==
  /\ Init /\ Owner!Init
  /\ owned=FALSE
  /\ priorState=state /\ priorOwner=ownerState
  /\ last="init"

Record ==
  /\ state="Live" /\ ownerState="Live"
  /\ owned'=TRUE /\ last'="record"
  /\ UNCHANGED <<state,event,ownerState,ownerEvent>>

RetireSession ==
  /\ ownerState="Live" /\ Next /\ event'="Retire"
  /\ owned'=FALSE /\ last'="retire_session"
  /\ UNCHANGED <<ownerState,ownerEvent>>

RetireStore ==
  /\ Owner!Next /\ ownerEvent'="Retire"
  /\ owned'=FALSE /\ last'="retire_store"
  /\ UNCHANGED <<state,event>>

Refused ==
  /\ (state="Retired" \/ ownerState="Retired")
  /\ UNCHANGED <<state,event,ownerState,ownerEvent,owned>>
  /\ last'="refused"

SafetyNext ==
  /\ (Record \/ RetireSession \/ RetireStore \/ Refused)
  /\ priorState'=state /\ priorOwner'=ownerState

SafetySpec == SafetyInit /\ [][SafetyNext]_<<state,event,ownerState,ownerEvent,owned,priorState,priorOwner,last>>
NoRevival == (priorState="Retired" => state="Retired") /\ (priorOwner="Retired" => ownerState="Retired")
RetiredNoAuthority == (state="Retired" \/ ownerState="Retired") => ~owned
NoLateRecord == last="record" => priorState="Live" /\ priorOwner="Live"
====
