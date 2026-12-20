---- MODULE PluginServiceSafety ----
EXTENDS PluginServicePhase, Naturals
VARIABLES generation, ticket, attempts, ready, stable
vars == <<state,event,generation,ticket,attempts,ready,stable>>
Start == Init /\ generation = 0 /\ ticket = 0 /\ attempts = 0 /\ ready = 0 /\ stable = FALSE
Launching == event' \in {"Launch", "Retry"}
Count == IF stable THEN 0 ELSE attempts
Advance == /\ Next
           /\ (Launching => generation < 5)
           /\ generation' = IF Launching THEN generation + 1 ELSE generation
           /\ ticket' \in 0..5 /\ ticket' = generation'
           /\ (event' = "Backoff" => Count < 3)
           /\ (event' = "Exhaust" => state = "Waiting" \/ Count = 3)
           /\ attempts' = CASE event' = "Launch" -> 0
                               [] event' = "Backoff" -> Count + 1
                               [] OTHER -> attempts
           /\ ready' = IF event' = "Handshake" THEN ticket' ELSE 0
           /\ stable' = FALSE
Survive == /\ state = "Ready" /\ ~stable /\ stable' = TRUE
           /\ UNCHANGED <<state,event,generation,ticket,attempts,ready>>
SafetySpec == Start /\ [][Advance \/ Survive]_vars
Bounded == attempts <= 3
Attached == IF state = "Ready" THEN ready = generation /\ ready > 0 ELSE ready = 0
Fresh == generation = ticket
====
