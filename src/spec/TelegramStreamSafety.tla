---- MODULE TelegramStreamSafety ----
EXTENDS TelegramStream
VARIABLES connected, inFlight, queued
vars == <<state,event,connected,inFlight,queued>>
Start == Init /\ connected = FALSE /\ inFlight = FALSE /\ queued = TRUE
Step == /\ Next
        /\ (event' = "Offer" => queued /\ connected /\ ~inFlight)
        /\ (event' = "Ack" => inFlight /\ connected)
        /\ connected' = CASE event'="Connect" -> TRUE
                        [] event' \in {"Disconnect","Stop"} -> FALSE
                        [] OTHER -> connected
        /\ inFlight' = (event' = "Offer")
        /\ queued' = IF event' = "Ack" THEN FALSE ELSE queued
Owner == /\ connected = (state \in {"Streaming","Pending"})
         /\ inFlight = (state="Pending")
         /\ (inFlight => queued)
         /\ (event="Ack" => ~queued)
SpecOwner == Start /\ [][Step]_vars
====
