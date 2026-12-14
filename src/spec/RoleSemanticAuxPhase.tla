\* GENERATED from role_semantic_aux_phase.inc -- DO NOT EDIT
\* Extend RoleSemanticAuxPhase in a separate module for business properties.
---- MODULE RoleSemanticAuxPhase ----

VARIABLES state, event

States == {"Before", "Accepted", "Receipt", "Joined"}
Events == {"Accept", "Receive", "Join"}
AllowedTerminals == {"Joined"}

Init == state = "Before" /\ event = "NONE"

Next ==
  \/ /\ state = "Before" /\ state' = "Accepted" /\ event' = "Accept"
  \/ /\ state = "Before" /\ state' = "Receipt" /\ event' = "Receive"
  \/ /\ state = "Accepted" /\ state' = "Receipt" /\ event' = "Receive"
  \/ /\ state = "Receipt" /\ state' = "Joined" /\ event' = "Join"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
