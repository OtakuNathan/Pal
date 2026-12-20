---- MODULE PluginSwitchSafety ----
EXTENDS PluginSwitchPhase, Naturals
VARIABLES active, issued, pending, busy, prior, receipt, oldBusy, responder, owner, previous, candidate
vars == <<state,event,active,issued,pending,busy,prior,receipt,oldBusy,responder,owner,previous,candidate>>
Start == Init /\ active = 0 /\ issued = 0 /\ pending = 0 /\ busy = FALSE
              /\ prior = 0 /\ receipt = 0 /\ oldBusy = FALSE /\ responder = 0
              /\ owner = 0 /\ previous = 0 /\ candidate = 0
Work == /\ state = "Open"
        /\ busy' = ~busy
        /\ UNCHANGED <<state,event,active,issued,pending,prior,receipt,oldBusy,responder,owner,previous,candidate>>
Stage == /\ state = "Open" /\ issued < 4 /\ Next
         /\ issued' = issued + 1 /\ pending' = issued' /\ prior' = active /\ previous' = owner
         /\ responder' = owner /\ UNCHANGED owner
         \* Restoring the builtin allocates a fresh generation but no sidecar.
         /\ candidate' \in (IF owner = 0 THEN {issued'} ELSE {0, issued'})
         /\ receipt' = 0 /\ oldBusy' = busy /\ UNCHANGED <<active,busy>>
Settle == /\ state # "Open" /\ Next
          /\ receipt' \in 1..issued /\ receipt' = pending
          /\ responder' \in 0..issued /\ responder' = previous
          /\ (event' = "Idle" => ~busy)
          /\ active' = IF event' = "Commit" THEN pending ELSE active
          /\ owner' = IF event' = "Commit" THEN candidate ELSE owner
          /\ UNCHANGED <<previous,candidate>>
          /\ pending' = IF state' = "Open" THEN 0 ELSE pending
          /\ UNCHANGED <<busy,oldBusy,issued,prior>>
SafetySpec == Start /\ [][Work \/ Stage \/ Settle]_vars
Exact == state = "Open" \/ pending = issued
BoundOwner == responder = previous
NoStale == receipt = 0 \/ receipt = issued
NoBusy == (state = "Ready" \/ event = "Commit") => ~oldBusy
OwnerPublication == IF event = "Commit" THEN owner = candidate ELSE owner = previous
Publication == IF event = "Commit" THEN active = issued /\ active > prior ELSE active = prior
====
