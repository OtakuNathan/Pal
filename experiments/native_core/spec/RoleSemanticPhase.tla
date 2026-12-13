\* GENERATED from role_semantic_phase.inc -- DO NOT EDIT
\* Extend RoleSemanticPhase in a separate module for business properties.
---- MODULE RoleSemanticPhase ----

VARIABLES state, event

States == {"Before", "Accepted", "Terminal", "Joined"}
Events == {"Retry", "Accept", "Advice", "Attempt", "Update", "Finish", "Join"}
AllowedTerminals == {"Joined"}

Init == state = "Before" /\ event = "NONE"

Next ==
  \/ /\ state = "Before" /\ state' = "Before" /\ event' = "Retry"
  \/ /\ state = "Before" /\ state' = "Accepted" /\ event' = "Accept"
  \/ /\ state = "Before" /\ state' = "Terminal" /\ event' = "Advice"
  \/ /\ state = "Accepted" /\ state' = "Accepted" /\ event' = "Attempt"
  \/ /\ state = "Accepted" /\ state' = "Accepted" /\ event' = "Update"
  \/ /\ state = "Accepted" /\ state' = "Terminal" /\ event' = "Finish"
  \/ /\ state = "Terminal" /\ state' = "Joined" /\ event' = "Join"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
