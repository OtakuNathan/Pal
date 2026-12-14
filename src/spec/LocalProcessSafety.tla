---- MODULE LocalProcessSafety ----
EXTENDS LocalProcessPhase
VARIABLES started, stopped, joined, valid
vars == <<state, event, started, stopped, joined, valid>>
Begin == Init /\ started = FALSE /\ stopped = FALSE /\ joined = FALSE /\ valid = TRUE
Step ==
  /\ Next
  /\ started' = (started \/ event' = "Spawn")
  /\ stopped' = (stopped \/ event' = "Stop")
  /\ joined' = (joined \/ event' = "Reap")
  /\ valid' = (valid /\ state # "Settled" /\
       CASE event' = "Submit" -> state = "Ready"
         [] event' = "Spawn" -> ~started /\ state = "Launching"
         [] event' = "Stop" -> started /\ ~stopped /\ ~joined
         [] event' = "Reap" -> started /\ ~joined
         [] event' = "Deliver" -> joined
         [] OTHER -> ~started)
SafetySpec == Begin /\ [][Step]_vars
OwnedChild == valid /\ (state = "Settled" /\ started => joined)
====
