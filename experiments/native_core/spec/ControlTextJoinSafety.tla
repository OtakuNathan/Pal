---- MODULE ControlTextJoinSafety ----
EXTENDS ControlTextJoinPhase, Naturals

VARIABLES actions, watchers, pinned
vars == <<state, event, actions, watchers, pinned>>
SafetyInit == Init /\ actions = 0 /\ watchers = 0 /\ pinned = TRUE
SafetyNext ==
  /\ Next
  /\ actions' = actions + (IF event' = "Action" THEN 1 ELSE 0)
  /\ watchers' = watchers + (IF event' = "Watcher" THEN 1 ELSE 0)
  /\ pinned' = (state' # "Joined")
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
ExactlyOnce == actions <= 1 /\ watchers <= 1
BothReceipts == (~pinned) <=> (actions = 1 /\ watchers = 1)
====
