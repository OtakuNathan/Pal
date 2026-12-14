\* GENERATED from tool_loop_mode.inc -- DO NOT EDIT
\* Extend ToolLoopMode in a separate module for business properties.
---- MODULE ToolLoopMode ----

VARIABLES state, event

States == {"Looping", "Finalization"}
Events == {"Finalize"}
AllowedTerminals == {"Finalization"}

Init == state = "Looping" /\ event = "NONE"

Next ==
  \/ /\ state = "Looping" /\ state' = "Finalization" /\ event' = "Finalize"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
