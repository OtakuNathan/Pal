---- MODULE GenerationFenceSafety ----
EXTENDS TLC
VARIABLES phase, step, writer, guard, marker, retired
vars == <<phase, step, writer, guard, marker, retired>>
Init == /\ phase = "Idle" /\ step = "idle"
        /\ writer = FALSE /\ guard = TRUE /\ marker = FALSE /\ retired = FALSE
Take == /\ phase = "Idle" /\ step = "idle" /\ ~writer
        /\ writer' = TRUE /\ step' = "acquiring"
        /\ UNCHANGED <<phase, guard, marker, retired>>
CloseGuard == /\ phase = "Idle" /\ writer /\ step = "acquiring" /\ guard /\ ~marker
              /\ guard' = FALSE /\ step' = "closed"
              /\ UNCHANGED <<phase, writer, marker, retired>>
CommitMarker == /\ phase = "Idle" /\ writer /\ step = "closed" /\ ~guard /\ ~marker
                /\ marker' = TRUE /\ phase' = "Held" /\ step' = "held"
                /\ UNCHANGED <<writer, guard, retired>>
AbandonAcquire == /\ phase = "Idle" /\ writer /\ ~marker
                  /\ phase' = "Abandoned" /\ step' = "abandoned" /\ writer' = FALSE
                  /\ guard' \in BOOLEAN
                  /\ marker' \in IF guard THEN {FALSE} ELSE BOOLEAN
                  /\ (~marker' \/ ~guard')
                  /\ UNCHANGED retired
Retire == /\ phase = "Held" /\ writer /\ marker /\ ~guard /\ ~retired
          /\ retired' = TRUE /\ UNCHANGED <<phase, step, writer, guard, marker>>
Restore == /\ phase = "Held" /\ writer /\ marker /\ ~guard /\ ~retired
           /\ guard' = TRUE /\ step' = "restoring"
           /\ UNCHANGED <<phase, writer, marker, retired>>
Release == /\ phase = "Held" /\ writer /\ marker
           /\ IF retired THEN ~guard ELSE guard
           /\ phase' = "Released" /\ step' = "released" /\ writer' = FALSE /\ marker' = FALSE
           /\ UNCHANGED <<guard, retired>>
AbandonHeld == /\ phase = "Held" /\ writer
               /\ phase' = "Abandoned" /\ step' = "abandoned" /\ writer' = FALSE
               /\ UNCHANGED <<guard, marker, retired>>
Recover == /\ phase = "Abandoned" /\ ~writer /\ (marker \/ (~retired /\ ~guard))
           /\ marker' = FALSE /\ guard' = ~retired
           /\ UNCHANGED <<phase, step, writer, retired>>
Next == Take \/ CloseGuard \/ CommitMarker \/ AbandonAcquire \/ Retire \/ Restore \/ Release \/ AbandonHeld \/ Recover
TypeOK == /\ phase \in {"Idle","Held","Released","Abandoned"}
          /\ step \in {"idle","acquiring","closed","held","restoring","released","abandoned"}
          /\ writer \in BOOLEAN /\ guard \in BOOLEAN /\ marker \in BOOLEAN /\ retired \in BOOLEAN
HeldOwns == phase = "Held" => writer /\ marker
HeldClosed == phase = "Held" /\ step = "held" => ~guard
RetiredReadOnly == retired => ~guard
ReleasedExact == phase = "Released" => ~writer /\ ~marker /\ (guard = ~retired)
AbandonedNoLease == phase = "Abandoned" => ~writer
Spec == Init /\ [][Next]_vars
====
