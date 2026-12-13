\* GENERATED from package_switch_phase.inc -- DO NOT EDIT
\* Extend PackageSwitchPhase in a separate module for business properties.
---- MODULE PackageSwitchPhase ----

VARIABLES state, event

States == {"Withdraw", "Publish", "Activate", "Cleanup", "Revert", "Restore", "Record", "Done"}
Events == {"Ok", "Fail", "AppliedError"}
AllowedTerminals == {"Done"}

Init == state = "Withdraw" /\ event = "NONE"

Next ==
  \/ /\ state = "Withdraw" /\ state' = "Publish" /\ event' = "Ok"
  \/ /\ state = "Withdraw" /\ state' = "Done" /\ event' = "Fail"
  \/ /\ state = "Publish" /\ state' = "Activate" /\ event' = "Ok"
  \/ /\ state = "Publish" /\ state' = "Restore" /\ event' = "Fail"
  \/ /\ state = "Publish" /\ state' = "Revert" /\ event' = "AppliedError"
  \/ /\ state = "Activate" /\ state' = "Record" /\ event' = "Ok"
  \/ /\ state = "Activate" /\ state' = "Cleanup" /\ event' = "Fail"
  \/ /\ state = "Cleanup" /\ state' = "Revert" /\ event' = "Ok"
  \/ /\ state = "Cleanup" /\ state' = "Done" /\ event' = "Fail"
  \/ /\ state = "Revert" /\ state' = "Restore" /\ event' = "Ok"
  \/ /\ state = "Revert" /\ state' = "Done" /\ event' = "Fail"
  \/ /\ state = "Revert" /\ state' = "Restore" /\ event' = "AppliedError"
  \/ /\ state = "Restore" /\ state' = "Done" /\ event' = "Ok"
  \/ /\ state = "Restore" /\ state' = "Done" /\ event' = "Fail"
  \/ /\ state = "Record" /\ state' = "Done" /\ event' = "Ok"
  \/ /\ state = "Record" /\ state' = "Done" /\ event' = "Fail"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
