---- MODULE ResidentSnapshotResetDebtSafety ----
EXTENDS ResidentResetCommit

VARIABLES prepared, sourceExact, successorExact, candidateRefs, candidateDebt,
          committed, durableHistory, durableLogical, durableRefs, durableDebt,
          published, visibleRefs, visibleDebt

(* Two physical records, only one belongs to the retired resident history.
   The other was never proven to be a retired History owner. *)
Original == {"historical", "unbound"}
Historical == {"historical"}

SafetyInit ==
  /\ Init /\ prepared=FALSE /\ sourceExact=FALSE /\ successorExact=FALSE
  /\ candidateRefs={} /\ candidateDebt={}
  /\ committed=FALSE /\ durableHistory=TRUE /\ durableLogical=TRUE
  /\ durableRefs=Original /\ durableDebt={}
  /\ published=FALSE /\ visibleRefs=Original /\ visibleDebt={}

Prepare ==
  /\ state="New" /\ ~prepared
  /\ prepared'=TRUE /\ sourceExact' \in BOOLEAN /\ successorExact' \in BOOLEAN
  /\ candidateRefs'=Original /\ candidateDebt'=Historical
  /\ UNCHANGED <<state,event,committed,durableHistory,durableLogical,durableRefs,durableDebt,published,visibleRefs,visibleDebt>>

Guard ==
  /\ prepared /\ sourceExact /\ successorExact /\ Next /\ event'="Guard"
  /\ UNCHANGED <<prepared,sourceExact,successorExact,candidateRefs,candidateDebt,committed,
                   durableHistory,durableLogical,durableRefs,durableDebt,published,visibleRefs,visibleDebt>>

Progress ==
  /\ Next /\ event' \in {"Prior","Stage","Target","Reconcile","Fail"}
  /\ UNCHANGED <<prepared,sourceExact,successorExact,candidateRefs,candidateDebt,committed,
                   durableHistory,durableLogical,durableRefs,durableDebt,published,visibleRefs,visibleDebt>>

Commit ==
  /\ state="Targeted" /\ Next /\ event'="Commit"
  /\ committed'=TRUE /\ durableHistory'=FALSE /\ durableLogical'=FALSE
  /\ durableRefs'=candidateRefs /\ durableDebt'=candidateDebt
  /\ UNCHANGED <<prepared,sourceExact,successorExact,candidateRefs,candidateDebt,published,visibleRefs,visibleDebt>>

Publish ==
  /\ committed /\ state \in {"Done","Failed"} /\ ~published
  /\ published'=TRUE /\ visibleRefs'=durableRefs /\ visibleDebt'=durableDebt
  /\ UNCHANGED <<state,event,prepared,sourceExact,successorExact,candidateRefs,candidateDebt,committed,
                   durableHistory,durableLogical,durableRefs,durableDebt>>

SafetyNext == Prepare \/ Guard \/ Progress \/ Commit \/ Publish
SafetySpec == SafetyInit /\ [][SafetyNext]_<<state,event,prepared,sourceExact,successorExact,candidateRefs,candidateDebt,
  committed,durableHistory,durableLogical,durableRefs,durableDebt,published,visibleRefs,visibleDebt>>

CommitNeedsProof == committed => prepared /\ sourceExact /\ successorExact
DurableTogether == (committed = ~durableHistory) /\ (committed = ~durableLogical)
RecordConservation == durableRefs=Original /\ visibleRefs=Original
DebtExact == durableDebt=IF committed THEN Historical ELSE {}
NoEarlyPublication == published => committed
VisibleDebtExact == visibleDebt=IF published THEN Historical ELSE {}
====
