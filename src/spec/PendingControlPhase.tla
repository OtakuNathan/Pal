\* GENERATED from pending_control_phase.inc -- DO NOT EDIT
\* Extend PendingControlPhase in a separate module for business properties.
---- MODULE PendingControlPhase ----

VARIABLES state, event

States == {"Prepared", "Waiting", "Confirm", "Think", "ExecutingGeneric", "ExecutingModel", "Retired"}
Events == {"PublishWaiting", "PublishConfirm", "PublishThink", "ConfirmCompact", "BeginGeneric", "BeginModel", "PauseGeneric", "NeedCompact", "Remove", "Expire"}
AllowedTerminals == {"Retired"}

Init == state = "Prepared" /\ event = "NONE"

Next ==
  \/ /\ state = "Prepared" /\ state' = "Waiting" /\ event' = "PublishWaiting"
  \/ /\ state = "Prepared" /\ state' = "Confirm" /\ event' = "PublishConfirm"
  \/ /\ state = "Prepared" /\ state' = "Think" /\ event' = "PublishThink"
  \/ /\ state = "Prepared" /\ state' = "Retired" /\ event' = "Remove"
  \/ /\ state = "Confirm" /\ state' = "Think" /\ event' = "ConfirmCompact"
  \/ /\ state = "Think" /\ state' = "ExecutingModel" /\ event' = "BeginModel"
  \/ /\ state = "Waiting" /\ state' = "ExecutingGeneric" /\ event' = "BeginGeneric"
  \/ /\ state = "ExecutingGeneric" /\ state' = "Waiting" /\ event' = "PauseGeneric"
  \/ /\ state = "ExecutingModel" /\ state' = "Confirm" /\ event' = "NeedCompact"
  \/ /\ state = "Waiting" /\ state' = "Retired" /\ event' = "Expire"
  \/ /\ state = "Confirm" /\ state' = "Retired" /\ event' = "Expire"
  \/ /\ state = "Think" /\ state' = "Retired" /\ event' = "Expire"
  \/ /\ state = "Waiting" /\ state' = "Retired" /\ event' = "Remove"
  \/ /\ state = "Confirm" /\ state' = "Retired" /\ event' = "Remove"
  \/ /\ state = "Think" /\ state' = "Retired" /\ event' = "Remove"
  \/ /\ state = "ExecutingGeneric" /\ state' = "Retired" /\ event' = "Remove"
  \/ /\ state = "ExecutingModel" /\ state' = "Retired" /\ event' = "Remove"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
