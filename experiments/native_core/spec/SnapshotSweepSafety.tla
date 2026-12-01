---- MODULE SnapshotSweepSafety ----
EXTENDS SnapshotLedgerPhase, Naturals
VARIABLES capture, retiring, preview, version, frozenVersion, ticket, nextTicket,
          last, attempted, priorTicket, priorState
Sweeping == state \in {"Sweeping","SweepingConservative"}
Tickets == 1..3

(* The native owner snapshots managed identities only after all capture
   and retirement effects and preview read pins are joined. Sweep owns that immutable inventory.
   Runtime restore externally fences Python history publication; this
   model checks the native admission boundary and exact sweep completion. *)
SafetyInit ==
  /\ Init /\ capture=FALSE /\ retiring=FALSE /\ preview=FALSE
  /\ version=0 /\ frozenVersion=0 /\ ticket=0 /\ nextTicket=1
  /\ last="init" /\ attempted=0 /\ priorTicket=0 /\ priorState=state

Capture ==
  /\ ~Sweeping /\ state#"Closed" /\ ~capture
  /\ capture'=TRUE /\ last'="capture"
  /\ UNCHANGED <<state,event,retiring,preview,version,frozenVersion,ticket,nextTicket,attempted>>

CaptureJoin ==
  /\ capture /\ capture'=FALSE /\ last'="capture_join"
  /\ UNCHANGED <<state,event,retiring,preview,version,frozenVersion,ticket,nextTicket,attempted>>

Preview ==
  /\ ~Sweeping /\ state#"Closed" /\ ~preview /\ ~retiring
  /\ preview'=TRUE /\ last'="preview"
  /\ UNCHANGED <<state,event,capture,retiring,version,frozenVersion,ticket,nextTicket,attempted>>

PreviewJoin ==
  /\ preview /\ preview'=FALSE /\ last'="preview_join"
  /\ UNCHANGED <<state,event,capture,retiring,version,frozenVersion,ticket,nextTicket,attempted>>

Claim ==
  /\ state="Active" /\ ~retiring /\ ~preview
  /\ retiring'=TRUE /\ last'="claim"
  /\ UNCHANGED <<state,event,capture,preview,version,frozenVersion,ticket,nextTicket,attempted>>

RetirementJoin ==
  /\ retiring /\ retiring'=FALSE /\ last'="retirement_join"
  /\ UNCHANGED <<state,event,capture,preview,version,frozenVersion,ticket,nextTicket,attempted>>

Mutate ==
  /\ ~Sweeping /\ state#"Closed"
  /\ version'=1-version /\ last'="mutate"
  /\ UNCHANGED <<state,event,capture,retiring,preview,frozenVersion,ticket,nextTicket,attempted>>

Begin ==
  /\ state="Active" /\ ~capture /\ ~retiring /\ ~preview
  /\ nextTicket \in Tickets
  /\ Next /\ event'="BeginSweep"
  /\ frozenVersion'=version /\ ticket'=nextTicket /\ nextTicket'=nextTicket+1
  /\ last'="begin" /\ attempted'=0
  /\ UNCHANGED <<capture,retiring,preview,version>>

Join ==
  /\ Sweeping
  /\ \E submitted \in Tickets:
       /\ attempted'=submitted
       /\ IF submitted=ticket THEN
            /\ Next /\ event'="EndSweep" /\ ticket'=0 /\ last'="join"
          ELSE
            /\ UNCHANGED <<state,event,ticket>> /\ last'="stale"
  /\ UNCHANGED <<capture,retiring,preview,version,frozenVersion,nextTicket>>

Disable ==
  /\ Next /\ event'="Disable" /\ last'="disable"
  /\ UNCHANGED <<capture,retiring,preview,version,frozenVersion,ticket,nextTicket,attempted>>

Close ==
  /\ ~capture /\ ~retiring /\ ~preview
  /\ Next /\ event'="Close" /\ last'="close"
  /\ UNCHANGED <<capture,retiring,preview,version,frozenVersion,ticket,nextTicket,attempted>>

SafetyNext ==
  /\ (Capture \/ CaptureJoin \/ Preview \/ PreviewJoin \/ Claim \/ RetirementJoin \/ Mutate \/ Begin \/ Join \/ Disable \/ Close)
  /\ priorTicket'=ticket /\ priorState'=state

SafetySpec == SafetyInit /\ [][SafetyNext]_<<state,event,capture,retiring,preview,version,frozenVersion,ticket,nextTicket,last,attempted,priorTicket,priorState>>
NoConcurrentEffect == Sweeping => ~capture /\ ~retiring /\ ~preview
NoRetireWhilePreview == ~(retiring /\ preview)
FrozenInventory == Sweeping => version=frozenVersion
TicketCoherent == (Sweeping <=> ticket#0) /\ (ticket#0 => ticket<nextTicket)
ExactJoin == last="join" => priorTicket#0 /\ attempted=priorTicket
NoSweepAfterDisable == last="begin" => priorState="Active"
ConservativeSticky == priorState="SweepingConservative" => state \in {"SweepingConservative","Conservative"}
ClosedJoined == state="Closed" => ~capture /\ ~retiring /\ ~preview /\ ticket=0
====
