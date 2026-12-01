---- MODULE WebSocketLifecycle ----
EXTENDS WebSocketPhase

(* The accepted event relation is generated from the C++ DSL. History
   flags make ordering and irreversible terminal authority explicit.
   UpgradeVerified represents a runtime-validated successful receipt;
   the actual CURL/socket/status guards are checked by C++ conformance
   tests, not inferred by this abstract relation. *)
VARIABLES begun, verified, detached, stopped

LifecycleInit ==
  /\ Init
  /\ begun = FALSE
  /\ verified = FALSE
  /\ detached = FALSE
  /\ stopped = FALSE

LifecycleNext ==
  /\ Next
  /\ begun' = (begun \/ event' = "Begin")
  /\ verified' = (verified \/ event' = "UpgradeVerified")
  /\ detached' = (detached \/ event' \in {"Detach", "Stop"})
  /\ stopped' = (stopped \/ event' = "Stop")

LifecycleSpec ==
  LifecycleInit /\ [][LifecycleNext]_<<state,event,begun,verified,detached,stopped>>

LifecycleTypeOK ==
  TypeOK /\ begun \in BOOLEAN /\ verified \in BOOLEAN
  /\ detached \in BOOLEAN /\ stopped \in BOOLEAN

OpenAfterVerified ==
  state = "Open" => begun /\ verified /\ event = "UpgradeVerified"

DetachedNoReopen ==
  detached => state \in {"Closed", "Stopping"}

StoppedAbsorbing ==
  stopped => state = "Stopping"

====
