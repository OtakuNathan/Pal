\* GENERATED from responses_item_phase.inc -- DO NOT EDIT
\* Extend ResponsesItemPhase in a separate module for business properties.
---- MODULE ResponsesItemPhase ----

VARIABLES state, event

States == {"Waiting", "BetweenItems", "ItemOpen", "BlockOpen", "BlockTextDone", "ArgumentsDone", "Settled"}
Events == {"Start", "Progress", "OpenItem", "OpenBlock", "TextDelta", "TextDone", "CloseBlock", "ArgumentDelta", "ArgumentDone", "CloseItem", "Settle"}
AllowedTerminals == {"Settled"}

Init == state = "Waiting" /\ event = "NONE"

Next ==
  \/ /\ state = "Waiting" /\ state' = "BetweenItems" /\ event' = "Start"
  \/ /\ state = "Waiting" /\ state' = "BetweenItems" /\ event' = "Progress"
  \/ /\ state = "BetweenItems" /\ state' = "BetweenItems" /\ event' = "Progress"
  \/ /\ state = "ItemOpen" /\ state' = "ItemOpen" /\ event' = "Progress"
  \/ /\ state = "BlockOpen" /\ state' = "BlockOpen" /\ event' = "Progress"
  \/ /\ state = "BlockTextDone" /\ state' = "BlockTextDone" /\ event' = "Progress"
  \/ /\ state = "ArgumentsDone" /\ state' = "ArgumentsDone" /\ event' = "Progress"
  \/ /\ state = "BetweenItems" /\ state' = "ItemOpen" /\ event' = "OpenItem"
  \/ /\ state = "ItemOpen" /\ state' = "BlockOpen" /\ event' = "OpenBlock"
  \/ /\ state = "BlockOpen" /\ state' = "BlockOpen" /\ event' = "TextDelta"
  \/ /\ state = "BlockOpen" /\ state' = "BlockTextDone" /\ event' = "TextDone"
  \/ /\ state = "BlockOpen" /\ state' = "ItemOpen" /\ event' = "CloseBlock"
  \/ /\ state = "BlockTextDone" /\ state' = "ItemOpen" /\ event' = "CloseBlock"
  \/ /\ state = "ItemOpen" /\ state' = "ItemOpen" /\ event' = "ArgumentDelta"
  \/ /\ state = "ItemOpen" /\ state' = "ArgumentsDone" /\ event' = "ArgumentDone"
  \/ /\ state = "ItemOpen" /\ state' = "BetweenItems" /\ event' = "CloseItem"
  \/ /\ state = "ArgumentsDone" /\ state' = "BetweenItems" /\ event' = "CloseItem"
  \/ /\ state = "Waiting" /\ state' = "Settled" /\ event' = "Settle"
  \/ /\ state = "BetweenItems" /\ state' = "Settled" /\ event' = "Settle"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
