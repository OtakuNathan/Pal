---- MODULE ArchiveAdmissionSafety ----
EXTENDS ArchiveAdmissionPhase, Naturals
CONSTANTS SkipCheckpoint, SkipRevision, SkipTargetFence
VARIABLES checkpoint, overlap, exact, committedAuthorized, committedExact, target, committedTarget
vars == <<state,event,checkpoint,overlap,exact,committedAuthorized,committedExact,target,committedTarget>>

(* The generated edge is eligible only for a confirmed checkpoint,
   no live overlap, and the exact authenticated predecessor. Later
   checkpoint/revision observations cannot invalidate its durable receipt. *)
SafetyInit == /\ Init
              /\ checkpoint \in BOOLEAN
              /\ overlap \in BOOLEAN
              /\ exact \in BOOLEAN
              /\ committedAuthorized = FALSE /\ committedExact = FALSE
              /\ target \in 1..2 /\ committedTarget = 0
Refresh == /\ checkpoint' \in BOOLEAN /\ overlap' \in BOOLEAN /\ exact' \in BOOLEAN
           /\ UNCHANGED <<state,event,committedAuthorized,committedExact,target,committedTarget>>
Retarget == /\ (state = "Prepared" \/ SkipTargetFence)
            /\ target' \in 1..2 /\ target' # target
            /\ checkpoint' = FALSE /\ exact' = FALSE
            /\ UNCHANGED <<state,event,overlap,committedAuthorized,committedExact,committedTarget>>
Commit == /\ Next
          /\ ((checkpoint /\ ~overlap) \/ SkipCheckpoint)
          /\ (exact \/ SkipRevision)
          /\ committedAuthorized' = (checkpoint /\ ~overlap)
          /\ committedExact' = exact
          /\ committedTarget' = target
          /\ UNCHANGED <<checkpoint,overlap,exact,target>>
SafetyNext == Refresh \/ Retarget \/ Commit
SafetySpec == SafetyInit /\ [][SafetyNext]_vars

NoUnauthorizedPromotion == state = "Committed" => committedAuthorized
NoStalePromotion == state = "Committed" => committedExact
CommittedTargetStable == state = "Committed" => target = committedTarget
====
