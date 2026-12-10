---- MODULE ResidentSnapshotCleanupSafety ----
EXTENDS ResidentJournalPhase
VARIABLES debt, refs, absent, confirmed, exact, guarded, published, acknowledged

Original == {"a","b","unbound","current"}
Retired == {"a","b"}

(* Payload/receipt companion to the generated journal relation.
   Two deletions may complete separately; a crash or unknown head
   publication does not justify publishing the detached live graph. *)
SafetyInit ==
  /\ Init /\ debt=Retired /\ refs=Original
  /\ absent={} /\ confirmed={} /\ exact=FALSE /\ guarded=FALSE
  /\ published=FALSE /\ acknowledged=FALSE

Load ==
  /\ Next /\ event'="Load"
  /\ confirmed'={} /\ exact'=FALSE /\ guarded'=FALSE
  /\ UNCHANGED <<debt,refs,absent,published,acknowledged>>

Prepare ==
  /\ state="Ready" /\ debt#{} /\ ~guarded
  /\ exact' \in BOOLEAN /\ guarded' \in BOOLEAN
  /\ UNCHANGED <<state,event,debt,refs,absent,confirmed,published,acknowledged>>

Remove ==
  /\ state="Ready" /\ exact /\ guarded /\ debt#{}
  /\ \E ref \in debt:
       /\ absent'=absent \cup {ref}
       /\ confirmed'=confirmed \cup {ref}
  /\ UNCHANGED <<state,event,debt,refs,exact,guarded,published,acknowledged>>

Retry ==
  /\ confirmed'={} /\ exact'=FALSE /\ guarded'=FALSE
  /\ UNCHANGED <<state,event,debt,refs,absent,published,acknowledged>>

Commit ==
  /\ state="Ready" /\ exact /\ guarded /\ debt#{} /\ confirmed=debt
  /\ Next /\ event'="Commit"
  /\ refs'=refs \ debt /\ debt'={} /\ acknowledged'=TRUE
  /\ UNCHANGED <<absent,confirmed,exact,guarded,published>>

Unknown ==
  /\ state="Ready" /\ exact /\ guarded /\ debt#{} /\ confirmed=debt
  /\ Next /\ event'="Unknown"
  /\ debt' \in {debt,{}}
  /\ refs'=IF debt'={} THEN refs \ debt ELSE refs
  /\ acknowledged'=FALSE /\ guarded'=FALSE
  /\ UNCHANGED <<absent,confirmed,exact,published>>

Publish ==
  /\ acknowledged /\ state="Ready" /\ ~published
  /\ published'=TRUE
  /\ UNCHANGED <<state,event,debt,refs,absent,confirmed,exact,guarded,acknowledged>>

SafetyNext == Load \/ Prepare \/ Remove \/ Retry \/ Commit \/ Unknown \/ Publish
SafetySpec == SafetyInit /\ [][SafetyNext]_<<state,event,debt,refs,absent,confirmed,exact,guarded,published,acknowledged>>

ExactDeletion == absent \subseteq Retired
Conservation == {"unbound","current"} \subseteq refs
NoEarlyAck == debt={} => Retired \subseteq absent
AllOrNothingDebt == debt=Retired \/ debt={}
NoEarlyPublication == published => acknowledged /\ debt={}
====
