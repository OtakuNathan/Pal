---- MODULE ArchiveCheckpointFence ----
EXTENDS ResidentJournalSlot, Naturals
VARIABLES head, observed, pending, held, exactEffect

(* One bounded sequence of authenticated checkpoint observations and
   external journal writers. Head numbers abstract exact authenticated
   identities, not equality of a bare sequence in the implementation.
   The generated archive slot owns admission and physical receipt join. *)
Vars == <<state,event,head,observed,pending,held,exactEffect>>
Start ==
  /\ Init /\ head = 1 /\ observed = 0
  /\ pending = 0 /\ held = FALSE /\ exactEffect = TRUE
Observe ==
  /\ state = "Idle"
  /\ observed' = head
  /\ UNCHANGED <<state,event,head,pending,held,exactEffect>>
ExternalWrite ==
  /\ ~held /\ head < 3
  /\ head' = head + 1
  /\ UNCHANGED <<state,event,observed,pending,held,exactEffect>>
Admit ==
  /\ observed # 0
  /\ Next /\ event' = "Admit"
  /\ pending' = observed
  /\ UNCHANGED <<head,observed,held,exactEffect>>
Guard ==
  /\ state = "Running" /\ ~held /\ pending = head
  /\ held' = TRUE
  /\ UNCHANGED <<state,event,head,observed,pending,exactEffect>>
Refuse ==
  /\ ~held
  /\ Next /\ event' = "Join"
  /\ pending' = 0
  /\ UNCHANGED <<head,observed,held,exactEffect>>
EffectJoin ==
  /\ held
  /\ Next /\ event' = "Join"
  /\ exactEffect' = (pending = head)
  /\ held' = FALSE /\ pending' = 0
  /\ UNCHANGED <<head,observed>>
Step == Observe \/ ExternalWrite \/ Admit \/ Guard \/ Refuse \/ EffectJoin
SafetySpec == Start /\ [][Step]_Vars
FenceExact == held => (state = "Running" /\ pending = head)
ArchiveExact == exactEffect
====
