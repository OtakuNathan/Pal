---- MODULE HumanControlRegistrySafety ----
EXTENDS ExecutionMountPhase, Naturals
VARIABLES otherState, otherEvent, routes, revision, pinned,
          last, granted, previousRoutes, previousRevision
Other == INSTANCE ExecutionMountPhase WITH state <- otherState, event <- otherEvent

(* Each contribution contains four distinct human namespace entries, including
   a command alias and the action. Both candidates collide on all four names.
   The registry's generated mount phases are shared infrastructure, not model
   execution admission. One issued pin survives withdrawal and replacement. *)
Names == {"command", "alias", "interaction", "action"}
Empty == [name \in Names |-> 0]
Rows(mount) == [name \in Names |-> mount]

SafetyInit ==
  /\ Init /\ Other!Init
  /\ routes=Empty /\ revision=0 /\ pinned=0
  /\ last="init" /\ granted=FALSE
  /\ previousRoutes=Empty /\ previousRevision=0

Install ==
  /\ routes=Empty
  /\ revision<4
  /\ \/ /\ state="Prepared" /\ Next /\ event'="Publish"
        /\ UNCHANGED <<otherState,otherEvent>>
        /\ routes'=Rows(1)
     \/ /\ otherState="Prepared" /\ Other!Next /\ otherEvent'="Publish"
        /\ UNCHANGED <<state,event>>
        /\ routes'=Rows(2)
  /\ revision'=revision+1 /\ last'="install"
  /\ UNCHANGED pinned /\ granted'=FALSE

Replace ==
  /\ routes#Empty /\ revision<4
  /\ Next /\ Other!Next
  /\ \/ /\ routes=Rows(1) /\ event'="Revoke" /\ otherEvent'="Publish"
        /\ routes'=Rows(2)
     \/ /\ routes=Rows(2) /\ event'="Publish" /\ otherEvent'="Revoke"
        /\ routes'=Rows(1)
  /\ revision'=revision+1 /\ last'="replace"
  /\ UNCHANGED pinned /\ granted'=FALSE

RejectCollision ==
  /\ routes#Empty
  /\ UNCHANGED <<state,event,otherState,otherEvent,routes,revision,pinned>>
  /\ last'="collision" /\ granted'=FALSE

Withdraw ==
  /\ routes#Empty /\ revision<4
  /\ \/ /\ routes=Rows(1) /\ Next /\ event'="Revoke"
        /\ UNCHANGED <<otherState,otherEvent>>
     \/ /\ routes=Rows(2) /\ Other!Next /\ otherEvent'="Revoke"
        /\ UNCHANGED <<state,event>>
  /\ routes'=Empty /\ revision'=revision+1 /\ last'="withdraw"
  /\ UNCHANGED pinned /\ granted'=FALSE

Capture ==
  /\ routes#Empty
  /\ pinned'=routes["action"]
  /\ UNCHANGED <<state,event,otherState,otherEvent,routes,revision>>
  /\ last'="capture" /\ granted'=FALSE

Dispatch ==
  /\ pinned#0
  /\ granted'=(pinned=routes["action"])
  /\ UNCHANGED <<state,event,otherState,otherEvent,routes,revision,pinned>>
  /\ last'="dispatch"

SafetyNext ==
  /\ (Install \/ Replace \/ RejectCollision \/ Withdraw \/ Capture \/ Dispatch)
  /\ previousRoutes'=routes /\ previousRevision'=revision

SafetySpec ==
  SafetyInit /\ [][SafetyNext]_<<state,event,otherState,otherEvent,routes,revision,pinned,
    last,granted,previousRoutes,previousRevision>>

AtomicPublication ==
  routes \in {Empty,Rows(1),Rows(2)}
PublishedOnly ==
  /\ (routes=Rows(1) => state="Published")
  /\ (routes=Rows(2) => otherState="Published")
NoStaleDispatch ==
  granted => pinned#0 /\ pinned=routes["action"]
NoPartialCollision ==
  last="collision" => routes=previousRoutes /\ revision=previousRevision
ExactReplacement ==
  last="replace" =>
    \/ /\ previousRoutes=Rows(1) /\ routes=Rows(2) /\ state="Revoked"
    \/ /\ previousRoutes=Rows(2) /\ routes=Rows(1) /\ otherState="Revoked"
RevisionCAS ==
  IF last \in {"install","withdraw","replace"} THEN revision=previousRevision+1
  ELSE revision=previousRevision
====
