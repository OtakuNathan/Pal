\* GENERATED from plugin_registration_phase.inc -- DO NOT EDIT
\* Extend PluginRegistrationPhase in a separate module for business properties.
---- MODULE PluginRegistrationPhase ----

VARIABLES state, event

States == {"Preparing", "Registered", "Publishing", "Active", "Withdrawing", "Cleaning", "Closed"}
Events == {"Claim", "Publish", "Commit", "Retire", "Abandon", "Withdraw", "Retry", "Close"}
AllowedTerminals == {"Closed"}

Init == state = "Preparing" /\ event = "NONE"

Next ==
  \/ /\ state = "Preparing" /\ state' = "Registered" /\ event' = "Claim"
  \/ /\ state = "Registered" /\ state' = "Publishing" /\ event' = "Publish"
  \/ /\ state = "Publishing" /\ state' = "Active" /\ event' = "Commit"
  \/ /\ state = "Preparing" /\ state' = "Withdrawing" /\ event' = "Retire"
  \/ /\ state = "Registered" /\ state' = "Withdrawing" /\ event' = "Retire"
  \/ /\ state = "Publishing" /\ state' = "Withdrawing" /\ event' = "Retire"
  \/ /\ state = "Active" /\ state' = "Withdrawing" /\ event' = "Retire"
  \/ /\ state = "Preparing" /\ state' = "Cleaning" /\ event' = "Abandon"
  \/ /\ state = "Registered" /\ state' = "Cleaning" /\ event' = "Abandon"
  \/ /\ state = "Publishing" /\ state' = "Cleaning" /\ event' = "Abandon"
  \/ /\ state = "Active" /\ state' = "Cleaning" /\ event' = "Abandon"
  \/ /\ state = "Withdrawing" /\ state' = "Cleaning" /\ event' = "Abandon"
  \/ /\ state = "Withdrawing" /\ state' = "Cleaning" /\ event' = "Withdraw"
  \/ /\ state = "Withdrawing" /\ state' = "Withdrawing" /\ event' = "Retry"
  \/ /\ state = "Cleaning" /\ state' = "Cleaning" /\ event' = "Retry"
  \/ /\ state = "Cleaning" /\ state' = "Closed" /\ event' = "Close"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
