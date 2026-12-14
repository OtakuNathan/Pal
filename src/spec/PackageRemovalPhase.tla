\* GENERATED from package_removal_phase.inc -- DO NOT EDIT
\* Extend PackageRemovalPhase in a separate module for business properties.
---- MODULE PackageRemovalPhase ----

VARIABLES state, event

States == {"Reserve", "Intent", "Detach", "Retire", "Forget", "Finalize", "Undo", "Recover", "Done"}
Events == {"Ok", "Fail", "CommittedError"}
AllowedTerminals == {"Done"}

Init == state = "Reserve" /\ event = "NONE"

Next ==
  \/ /\ state = "Reserve" /\ state' = "Done" /\ event' = "Fail"
  \/ /\ state = "Reserve" /\ state' = "Intent" /\ event' = "Ok"
  \/ /\ state = "Intent" /\ state' = "Undo" /\ event' = "Fail"
  \/ /\ state = "Intent" /\ state' = "Detach" /\ event' = "Ok"
  \/ /\ state = "Detach" /\ state' = "Undo" /\ event' = "Fail"
  \/ /\ state = "Detach" /\ state' = "Recover" /\ event' = "CommittedError"
  \/ /\ state = "Detach" /\ state' = "Retire" /\ event' = "Ok"
  \/ /\ state = "Retire" /\ state' = "Recover" /\ event' = "Fail"
  \/ /\ state = "Retire" /\ state' = "Forget" /\ event' = "Ok"
  \/ /\ state = "Forget" /\ state' = "Recover" /\ event' = "Fail"
  \/ /\ state = "Forget" /\ state' = "Finalize" /\ event' = "Ok"
  \/ /\ state = "Finalize" /\ state' = "Recover" /\ event' = "Fail"
  \/ /\ state = "Finalize" /\ state' = "Done" /\ event' = "Ok"
  \/ /\ state = "Undo" /\ state' = "Done" /\ event' = "Ok"
  \/ /\ state = "Undo" /\ state' = "Done" /\ event' = "Fail"
  \/ /\ state = "Recover" /\ state' = "Done" /\ event' = "Ok"
  \/ /\ state = "Recover" /\ state' = "Done" /\ event' = "Fail"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
