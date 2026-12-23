---- MODULE TelegramPollSafety ----
EXTENDS TelegramPoll
VARIABLES pending, busy, held, stopping
vars == <<state, event, pending, busy, held, stopping>>
Start == Init /\ pending = FALSE /\ busy = FALSE /\ held = FALSE /\ stopping = FALSE

Step ==
  /\ Next
  /\ (event' = "Flush" => pending)
  /\ (event' = "Stop" => ~pending)
  /\ pending' = CASE event' = "Enqueued" -> TRUE
                   [] event' \in {"Empty","Batch","Confirmed"} -> FALSE
                   [] OTHER -> pending
  /\ busy' = (event' = "Fetch")
  /\ held' = (event' \in {"Batch", "Resolve", "Located", "Downloaded", "Rejected", "Borrow", "Granted", "Imported", "Published", "Settled", "Unsettled"})
  /\ stopping' = (stopping \/ event' \in {"Stop","Flush"})

Owner == /\ busy = (state = "Requesting")
         /\ held = (state \in {"Offering", "Lookup", "Download", "Acquiring", "Importing", "Publishing", "Settling"})
         /\ stopping = (state \in {"Confirming","Closed"})
         /\ (state = "Confirming" => pending)
         /\ (state = "Closed" /\ pending => event = "Unconfirmed")
         /\ (state = "Backoff" => event = "Failure")
SpecOwner == Start /\ [][Step]_vars
====
