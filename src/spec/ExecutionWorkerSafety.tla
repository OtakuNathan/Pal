---- MODULE ExecutionWorkerSafety ----
EXTENDS ExecutionWorkerPhase
VARIABLES gateState, gateEvent, attached, observed, started, previous
Gate == INSTANCE ExecutionGateTicket WITH state <- gateState, event <- gateEvent

(* One reserved worker under a granted lifecycle ticket. The external
   executor's actual terminal observation is a separate action. Neither
   request cancellation nor waiter cancellation is evidence of exit. *)
SafetyInit ==
  /\ Init
  /\ gateState="Granted" /\ gateEvent="Grant"
  /\ attached=TRUE /\ observed="none" /\ started=FALSE /\ previous=state

Claim ==
  /\ Next /\ event'="Claim" /\ observed="none"
  /\ started'=TRUE
  /\ UNCHANGED <<gateState,gateEvent,attached,observed>>

Cancel ==
  /\ Next /\ event'="Cancel"
  /\ UNCHANGED <<gateState,gateEvent,attached,observed,started>>

Observe ==
  /\ observed="none"
  /\ (\/ /\ state \in {"Running","Cancelling"}
         /\ observed' \in {"returned","raised"}
      \/ /\ state \in {"Queued","CancelledQueued"}
         /\ observed' \in {"executor_cancelled","submission_failed","claim_failed"}
      \/ /\ state="CancelledQueued" /\ observed'="skipped")
  /\ UNCHANGED <<state,event,gateState,gateEvent,attached,started>>

SettleStarted ==
  /\ Next /\ event'="SettleStarted"
  /\ observed \in {"returned","raised"}
  /\ attached'=FALSE
  /\ UNCHANGED <<gateState,gateEvent,observed,started>>

SettleUnstarted ==
  /\ Next /\ event'="SettleUnstarted"
  /\ observed \in {"skipped","executor_cancelled","submission_failed","claim_failed"}
  /\ attached'=FALSE
  /\ UNCHANGED <<gateState,gateEvent,observed,started>>

Release ==
  /\ ~attached
  /\ Gate!Next /\ gateEvent'="Release"
  /\ UNCHANGED <<state,event,attached,observed,started>>

SafetyNext ==
  /\ (Claim \/ Cancel \/ Observe \/ SettleStarted \/ SettleUnstarted \/ Release)
  /\ previous'=state

SafetySpec ==
  SafetyInit /\ [][SafetyNext]_<<state,event,gateState,gateEvent,attached,observed,started,previous>>

NoStartAfterCancel == previous="CancelledQueued" => state # "Running"
NoEarlySettlement == state="Settled" => observed # "none"
NoEarlyRelease == gateState="Released" => state="Settled" /\ observed # "none"
AttachmentCoherent == attached = (state # "Settled")
ClaimCoherent ==
  /\ (state \in {"Running","Cancelling"} => started)
  /\ (state \in {"Queued","CancelledQueued"} => ~started)
  /\ (observed \in {"returned","raised"} => started)
  /\ (observed \in {"skipped","executor_cancelled","submission_failed","claim_failed"} => ~started)
NoRevival == previous="Settled" => state="Settled"
====
