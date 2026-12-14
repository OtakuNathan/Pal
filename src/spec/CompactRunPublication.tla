---- MODULE CompactRunPublication ----
EXTENDS CompactRunPhase
VARIABLES slot, cutEvent, installed, previous

Cut == INSTANCE HistoryCutTxn WITH state <- slot, event <- cutEvent

(* One admitted run and one abstract left replacement. Owner/candidate
   identities, deadlines and physical payload validation are runtime guards.
   Cancellation/failure can win after prepare, but never after publication.
   We compose the actual generated relations rather than reproducing edges. *)

CombinedInit == Init /\ Cut!Init /\ installed = FALSE /\ previous = state

ReadyOrClose ==
  /\ Next /\ event' # "Commit"
  /\ UNCHANGED <<slot,cutEvent,installed>>

Prepare ==
  /\ state = "Ready"
  /\ Cut!Next /\ cutEvent' = "Prepare"
  /\ UNCHANGED <<state,event,installed>>

Abort ==
  /\ Cut!Next /\ cutEvent' = "Abort"
  /\ UNCHANGED <<state,event,installed>>

Install ==
  /\ Cut!Next /\ cutEvent' = "Publish"
  /\ Next /\ event' = "Commit"
  /\ installed' = TRUE

CombinedNext ==
  /\ (ReadyOrClose \/ Prepare \/ Abort \/ Install)
  /\ previous' = state

CombinedSpec ==
  CombinedInit /\ [][CombinedNext]_<<state,event,slot,cutEvent,installed,previous>>

AtomicWinner == installed = (state = "Committed")
NoLateWinner == previous \in AllowedTerminals => state = previous
CommitHadReady == state = "Committed" => previous \in {"Ready", "Committed"}
ReservationAfterCloseCanAbort ==
  (slot = "Prepared" /\ state \in {"Cancelled", "Failed"}) => ENABLED Abort
====
