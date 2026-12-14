---- MODULE DialogueSnapshotCompactSafety ----
EXTENDS DialoguePhase
(* Payload obligations for the generated Compact lifecycle. A physical
   identity may be shared across the L/R boundary. Unbound records have
   no retirement authority. The successor keeps all records until the
   separate authenticated cleanup transaction can join. *)
VARIABLES prepared, sourceExact, payloadExact, candidateDebt, candidateRefs,
          candidateHistory, installed, committed, durableDebt, durableRefs, durableHistory
Left == {"left","shared"}
Right == {"right","shared"}
Original == Left \cup Right \cup {"unbound"}
Retired == Left \ Right
vars == <<state,event,prepared,sourceExact,payloadExact,candidateDebt,candidateRefs,candidateHistory,
         installed,committed,durableDebt,durableRefs,durableHistory>>
SafetyInit ==
  /\ Init /\ prepared=FALSE /\ sourceExact=TRUE /\ payloadExact=TRUE
  /\ candidateDebt={} /\ candidateRefs={} /\ candidateHistory={}
  /\ installed=FALSE /\ committed=FALSE
  /\ durableDebt={} /\ durableRefs=Original /\ durableHistory=Left \cup Right

Boot ==
  /\ Next /\ event' \in {"Restore","Restored"}
  /\ UNCHANGED <<prepared,sourceExact,payloadExact,candidateDebt,candidateRefs,candidateHistory,
                   installed,committed,durableDebt,durableRefs,durableHistory>>

Prepare ==
  /\ Next /\ event'="BindCompact" /\ ~prepared
  /\ prepared'=TRUE
  /\ candidateDebt'=Retired /\ candidateRefs'=Original /\ candidateHistory'=Right
  /\ UNCHANGED <<sourceExact,payloadExact,installed,committed,durableDebt,durableRefs,durableHistory>>

Progress ==
  /\ Next /\ event' \in {"MeasureCompact","OpenCompact","ObserveCompact","JoinCompact","ArchiveCompact","Finish","Fault"}
  /\ UNCHANGED <<prepared,sourceExact,payloadExact,candidateDebt,candidateRefs,candidateHistory,
                   installed,committed,durableDebt,durableRefs,durableHistory>>

Revalidate ==
  /\ state="CompactArchiving" /\ ~installed
  /\ sourceExact' \in BOOLEAN /\ payloadExact' \in BOOLEAN
  /\ UNCHANGED <<state,event,prepared,candidateDebt,candidateRefs,candidateHistory,
                   installed,committed,durableDebt,durableRefs,durableHistory>>

Install ==
  /\ prepared /\ sourceExact /\ payloadExact /\ Next /\ event'="SaveCompact"
  /\ installed'=TRUE
  /\ UNCHANGED <<prepared,sourceExact,payloadExact,candidateDebt,candidateRefs,candidateHistory,
                   committed,durableDebt,durableRefs,durableHistory>>

Save ==
  /\ installed /\ Next /\ event'="ReconcileCompact"
  /\ committed'=TRUE
  /\ durableDebt'=candidateDebt /\ durableRefs'=candidateRefs /\ durableHistory'=candidateHistory
  /\ UNCHANGED <<prepared,sourceExact,payloadExact,candidateDebt,candidateRefs,candidateHistory,installed>>

SafetyNext == Boot \/ Prepare \/ Progress \/ Revalidate \/ Install \/ Save
SafetySpec == SafetyInit /\ [][SafetyNext]_vars

InstallNeedsExact == installed => prepared /\ sourceExact /\ payloadExact
PhysicalConservation == durableRefs=Original
ExactDebt == durableDebt=IF committed THEN Retired ELSE {}
RetainedHistory == durableHistory=IF committed THEN Right ELSE Left \cup Right
AtomicPublication == committed => installed /\ durableDebt=Retired /\ durableHistory=Right
====
