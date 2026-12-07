---- MODULE ArchiveAdmissionSafety ----
EXTENDS ArchiveAdmissionPhase
CONSTANTS SkipCheckpoint, SkipRevision
VARIABLES checkpoint, overlap, exact, committedAuthorized, committedExact
vars == <<state,event,checkpoint,overlap,exact,committedAuthorized,committedExact>>

(* The generated edge is eligible only for a confirmed checkpoint,
   no live overlap, and the exact authenticated predecessor. Later
   checkpoint/revision observations cannot invalidate its durable receipt. *)
SafetyInit == /\ Init
              /\ checkpoint \in BOOLEAN
              /\ overlap \in BOOLEAN
              /\ exact \in BOOLEAN
              /\ committedAuthorized = FALSE /\ committedExact = FALSE
Refresh == /\ checkpoint' \in BOOLEAN /\ overlap' \in BOOLEAN /\ exact' \in BOOLEAN
           /\ UNCHANGED <<state,event,committedAuthorized,committedExact>>
Commit == /\ Next
          /\ ((checkpoint /\ ~overlap) \/ SkipCheckpoint)
          /\ (exact \/ SkipRevision)
          /\ committedAuthorized' = (checkpoint /\ ~overlap)
          /\ committedExact' = exact
          /\ UNCHANGED <<checkpoint,overlap,exact>>
SafetyNext == Refresh \/ Commit
SafetySpec == SafetyInit /\ [][SafetyNext]_vars

NoUnauthorizedPromotion == state = "Committed" => committedAuthorized
NoStalePromotion == state = "Committed" => committedExact
====
