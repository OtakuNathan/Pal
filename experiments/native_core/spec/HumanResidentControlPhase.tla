\* GENERATED from human_resident_control_phase.inc -- DO NOT EDIT
\* Extend HumanResidentControlPhase in a separate module for business properties.
---- MODULE HumanResidentControlPhase ----

VARIABLES state, event

States == {"Idle", "Catalogue", "TargetRoute", "Advice", "Profile", "Compact", "Confirm", "Rebind", "Closed"}
Events == {"CatalogueQuery", "SwitchQuery", "ConfirmQuery", "ProfileQuery", "ProfileConfirm", "ProfileCompact", "CompactCommitted", "RouteBound", "SelectionCommitted", "Finish", "Close"}
AllowedTerminals == {"Closed"}

Init == state = "Idle" /\ event = "NONE"

Next ==
  \/ /\ state = "Idle" /\ state' = "Catalogue" /\ event' = "CatalogueQuery"
  \/ /\ state = "Idle" /\ state' = "TargetRoute" /\ event' = "SwitchQuery"
  \/ /\ state = "Idle" /\ state' = "Confirm" /\ event' = "ConfirmQuery"
  \/ /\ state = "Idle" /\ state' = "Profile" /\ event' = "ProfileQuery"
  \/ /\ state = "Profile" /\ state' = "Confirm" /\ event' = "ProfileConfirm"
  \/ /\ state = "Profile" /\ state' = "Compact" /\ event' = "ProfileCompact"
  \/ /\ state = "Compact" /\ state' = "Rebind" /\ event' = "CompactCommitted"
  \/ /\ state = "TargetRoute" /\ state' = "Advice" /\ event' = "RouteBound"
  \/ /\ state = "Confirm" /\ state' = "Rebind" /\ event' = "SelectionCommitted"
  \/ /\ state = "Confirm" /\ state' = "Rebind" /\ event' = "CompactCommitted"
  \/ /\ state = "Catalogue" /\ state' = "Idle" /\ event' = "Finish"
  \/ /\ state = "TargetRoute" /\ state' = "Idle" /\ event' = "Finish"
  \/ /\ state = "Advice" /\ state' = "Idle" /\ event' = "Finish"
  \/ /\ state = "Profile" /\ state' = "Idle" /\ event' = "Finish"
  \/ /\ state = "Compact" /\ state' = "Idle" /\ event' = "Finish"
  \/ /\ state = "Confirm" /\ state' = "Idle" /\ event' = "Finish"
  \/ /\ state = "Rebind" /\ state' = "Idle" /\ event' = "Finish"
  \/ /\ state = "Idle" /\ state' = "Closed" /\ event' = "Close"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
